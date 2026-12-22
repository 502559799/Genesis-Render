/*
 * Genesis Render - AudioServer implementation
 */
#include "audio/audio_server.hpp"
#include "external/json.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "resource/resource_types.hpp"

#include <SDL2/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <numeric>
#include <unordered_set>

namespace Genesis
{
    namespace Audio
    {
        AudioServer::AudioServer() = default;

        AudioServer::~AudioServer()
        {
            shutdown();
        }

        bool AudioServer::initialize(const AudioServerConfig &config)
        {
            shutdown();

            {
                std::lock_guard<std::mutex> lock(mutex_);
                sample_rate_ = std::max<uint32_t>(8000, config.sample_rate);
                buffer_frames_ = std::clamp<uint32_t>(config.buffer_frames, 64, 4096);
                deterministic_ = config.deterministic;
                suspended_ = false;
                simulation_suspended_ = false;
                preview_monitor_ = false;
                playback_speed_scale_ = 1.0f;
                deterministic_frame_accum_ = 0.0;
                preview_frame_accum_ = 0.0;
                current_bus_layout_path_.clear();
                snapshots_.clear();
                active_snapshot_name_.clear();
                snapshot_transition_ = SnapshotTransition{};
                total_mixed_frames_ = 0;
                callback_count_ = 0;
                voice_scratch_.resize(buffer_frames_);
                driver_name_ = deterministic_ ? "deterministic" : "offline";
            }

            resetDefaultBusLayout();
            if (!config.default_bus_layout_path.empty() && ResourceIO::fileExists(config.default_bus_layout_path))
            {
                std::string err;
                if (!loadBusLayoutFile(config.default_bus_layout_path, &err))
                {
                    GEN_LOG_WARN("[AudioServer] failed to load bus layout '%s': %s (using built-in default)",
                                 config.default_bus_layout_path.c_str(), err.c_str());
                }
                else
                {
                    // Engine default bus layout is not a scene-authored custom override.
                    std::lock_guard<std::mutex> lock(mutex_);
                    current_bus_layout_path_.clear();
                }
            }

            if (!config.deterministic && config.open_output_device)
            {
                if (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0)
                {
                    sdl_audio_inited_ = true;
                    SDL_AudioSpec want{};
                    want.freq = static_cast<int>(sample_rate_);
                    want.format = AUDIO_F32SYS;
                    want.channels = 2;
                    want.samples = static_cast<Uint16>(buffer_frames_);
                    want.callback = &AudioServer::sdlAudioCallback;
                    want.userdata = this;

                    SDL_AudioSpec have{};
                    const SDL_AudioDeviceID dev = SDL_OpenAudioDevice(
                        nullptr, 0, &want, &have, SDL_AUDIO_ALLOW_FREQUENCY_CHANGE | SDL_AUDIO_ALLOW_SAMPLES_CHANGE);
                    if (dev != 0)
                    {
                        {
                            std::lock_guard<std::mutex> lock(mutex_);
                            sdl_device_id_ = static_cast<uint32_t>(dev);
                            if (have.freq > 0) sample_rate_ = static_cast<uint32_t>(have.freq);
                            if (have.samples > 0) buffer_frames_ = static_cast<uint32_t>(have.samples);
                            voice_scratch_.resize(buffer_frames_);
                            for (auto &b : buses_)
                            {
                                b.analyzer.reset(sample_rate_);
                                for (auto &fx : b.effects)
                                    if (fx) fx->prepare(sample_rate_);
                            }
                            const char *drv = SDL_GetCurrentAudioDriver();
                            driver_name_ = drv ? drv : "sdl2";
                        }
                        SDL_PauseAudioDevice(dev, 0);
                        GEN_LOG_INFO("[AudioServer] opened hardware callback audio (%s, %u Hz, %u frames)",
                                     driver_name_.c_str(), sample_rate_, buffer_frames_);
                    }
                    else
                    {
                        GEN_LOG_WARN("[AudioServer] SDL_OpenAudioDevice unavailable (%s) - falling back to deterministic mixer",
                                     SDL_GetError());
                        std::lock_guard<std::mutex> lock(mutex_);
                        deterministic_ = true;
                        driver_name_ = "deterministic-fallback";
                    }
                }
                else
                {
                    GEN_LOG_WARN("[AudioServer] SDL_InitSubSystem(SDL_INIT_AUDIO) failed (%s) - falling back to deterministic mixer",
                                 SDL_GetError());
                    std::lock_guard<std::mutex> lock(mutex_);
                    deterministic_ = true;
                    driver_name_ = "deterministic-fallback";
                }
            }

            initialized_ = true;
            return true;
        }

        void AudioServer::shutdown()
        {
            if (sdl_device_id_ != 0)
            {
                SDL_PauseAudioDevice(static_cast<SDL_AudioDeviceID>(sdl_device_id_), 1);
                SDL_CloseAudioDevice(static_cast<SDL_AudioDeviceID>(sdl_device_id_));
                sdl_device_id_ = 0;
            }
            if (sdl_audio_inited_)
            {
                SDL_QuitSubSystem(SDL_INIT_AUDIO);
                sdl_audio_inited_ = false;
            }

            std::lock_guard<std::mutex> lock(mutex_);
            voices_.clear();
            buses_.clear();
            snapshots_.clear();
            active_snapshot_name_.clear();
            snapshot_transition_ = SnapshotTransition{};
            current_bus_layout_path_.clear();
            preview_monitor_ = false;
            stream_cache_.clear();
            stream_lru_.clear();
            remap_callbacks_.clear();
            initialized_ = false;
        }

        void AudioServer::setDeterministic(bool deterministic)
        {
            if (sdl_device_id_ != 0)
            {
                SDL_PauseAudioDevice(static_cast<SDL_AudioDeviceID>(sdl_device_id_), deterministic ? 1 : 0);
            }
            std::lock_guard<std::mutex> lock(mutex_);
            deterministic_ = deterministic;
            deterministic_frame_accum_ = 0.0;
        }

        void AudioServer::setSuspended(bool suspended)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            suspended_ = suspended;
        }

        void AudioServer::setSimulationSuspended(bool suspended)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            simulation_suspended_ = suspended;
        }

        void AudioServer::setPreviewMonitor(bool enabled)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            preview_monitor_ = enabled;
        }

        bool AudioServer::previewMonitor() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            return preview_monitor_;
        }

        float AudioServer::playbackSpeedScale() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            return playback_speed_scale_;
        }

        void AudioServer::setPlaybackSpeedScale(float scale)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            playback_speed_scale_ = Math::clampf(scale, 0.1f, 4.0f);
        }

        //======================================================================
        // Stream Cache
        //======================================================================
        void AudioServer::setStreamLoadHook(StreamLoadHook hook)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stream_load_hook_ = std::move(hook);
        }

        AudioStreamPtr AudioServer::loadStream(const std::string &path, bool cache, std::string *error)
        {
            if (path.empty())
            {
                if (error) *error = "Empty audio path";
                return nullptr;
            }

            const std::string canon = ResourceIO::canonicalPathIdentity(path);
            StreamLoadHook hook;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (cache)
                {
                    const std::string k = canon.empty() ? path : canon;
                    auto it = stream_cache_.find(k);
                    if (it != stream_cache_.end() && it->second)
                    {
                        stream_lru_[k] = ++stream_lru_clock_;
                        return it->second;
                    }
                    auto it2 = stream_cache_.find(path);
                    if (it2 != stream_cache_.end() && it2->second)
                    {
                        stream_lru_[path] = ++stream_lru_clock_;
                        return it2->second;
                    }
                }
                hook = stream_load_hook_;
            }

            AudioStreamPtr stream;
            if (hook) stream = hook(path, error);
            if (!stream) stream = loadAudioStream(path, error);

            if (stream && cache)
            {
                std::lock_guard<std::mutex> lock(mutex_);
                const std::string k = canon.empty() ? path : canon;
                stream_cache_[k] = stream;
                stream_lru_[k] = ++stream_lru_clock_;
                uint64_t total = 0;
                for (const auto &kv : stream_cache_)
                    if (kv.second && !kv.second->isProcedural())
                        total += kv.second->frameCount() * sizeof(StereoFrame);
                if (total > stream_peak_bytes_) stream_peak_bytes_ = total;
            }
            return stream;
        }

        void AudioServer::invalidateStream(const std::string &path)
        {
            if (path.empty()) return;
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto it = stream_cache_.begin(); it != stream_cache_.end();)
            {
                if (it->first == path || ResourceIO::samePhysicalFile(it->first, path))
                {
                    stream_lru_.erase(it->first);
                    it = stream_cache_.erase(it);
                }
                else
                    ++it;
            }
        }

        void AudioServer::clearStreamCache()
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stream_cache_.clear();
            stream_lru_.clear();
        }

        uint64_t AudioServer::streamCacheBytes() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            uint64_t total = 0;
            for (const auto &kv : stream_cache_)
                if (kv.second && !kv.second->isProcedural())
                    total += kv.second->frameCount() * sizeof(StereoFrame);
            return total;
        }

        void AudioServer::collectStreamMemoryStats(Assets::MemoryCategoryStats &out_stats,
                                                   std::vector<Assets::ResidentResourceInfo> *out_items) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            out_stats.name = "CPU Audio Streams";
            out_stats.used_bytes = 0;
            out_stats.item_count = 0;
            out_stats.peak_bytes = stream_peak_bytes_;
            out_stats.evicted_items = stream_evicted_items_;
            out_stats.evicted_bytes = stream_evicted_bytes_;

            std::unordered_set<const AudioStream *> active_streams;
            for (const auto &v : voices_)
                if (v.id != kInvalidVoiceId && v.stream) active_streams.insert(v.stream.get());

            for (const auto &kv : stream_cache_)
            {
                if (!kv.second || kv.second->isProcedural()) continue;
                const uint64_t bytes = kv.second->frameCount() * sizeof(StereoFrame);
                out_stats.used_bytes += bytes;
                out_stats.item_count += 1;
                if (out_items)
                {
                    Assets::ResidentResourceInfo info;
                    info.key = kv.first;
                    info.category = "Audio Stream";
                    info.bytes = bytes;
                    auto lit = stream_lru_.find(kv.first);
                    info.last_used = (lit != stream_lru_.end()) ? lit->second : 0;
                    info.pinned = (active_streams.count(kv.second.get()) > 0 || kv.second.use_count() > 1);
                    out_items->push_back(std::move(info));
                }
            }
            if (out_stats.used_bytes > out_stats.peak_bytes) out_stats.peak_bytes = out_stats.used_bytes;
        }

        Assets::EvictionResult AudioServer::trimStreamCache(uint64_t max_bytes)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            Assets::EvictionResult res;
            std::unordered_set<const AudioStream *> active_streams;
            for (const auto &v : voices_)
                if (v.id != kInvalidVoiceId && v.stream) active_streams.insert(v.stream.get());

            struct Cand { std::string key; uint64_t bytes; uint64_t lru; };
            std::vector<Cand> cands;
            uint64_t total = 0;
            for (const auto &kv : stream_cache_)
            {
                if (!kv.second || kv.second->isProcedural()) continue;
                const uint64_t b = kv.second->frameCount() * sizeof(StereoFrame);
                total += b;
                if (active_streams.count(kv.second.get()) == 0 && kv.second.use_count() == 1)
                {
                    auto lit = stream_lru_.find(kv.first);
                    cands.push_back({kv.first, b, lit != stream_lru_.end() ? lit->second : 0});
                }
            }
            if (total <= max_bytes) return res;
            std::sort(cands.begin(), cands.end(), [](const Cand &a, const Cand &b) { return a.lru < b.lru; });
            for (const auto &c : cands)
            {
                if (total <= max_bytes) break;
                stream_cache_.erase(c.key);
                stream_lru_.erase(c.key);
                total = (total > c.bytes) ? (total - c.bytes) : 0;
                res.evicted_items += 1;
                res.evicted_bytes += c.bytes;
                stream_evicted_items_ += 1;
                stream_evicted_bytes_ += c.bytes;
            }
            return res;
        }

        //======================================================================
        // Bus Graph Management
        //======================================================================
        int AudioServer::findBusIndexLocked(const std::string &name) const
        {
            for (size_t i = 0; i < buses_.size(); ++i)
            {
                if (buses_[i].name == name) return static_cast<int>(i);
            }
            return -1;
        }

        std::string AudioServer::makeUniqueBusNameLocked(const std::string &desired, int ignore_idx) const
        {
            std::string base = desired.empty() ? "Bus" : desired;
            auto exists = [&](const std::string &candidate) -> bool
            {
                for (size_t i = 0; i < buses_.size(); ++i)
                {
                    if (static_cast<int>(i) == ignore_idx) continue;
                    if (buses_[i].name == candidate) return true;
                }
                return false;
            };

            if (!exists(base)) return base;
            for (int n = 2; n < 1000; ++n)
            {
                std::string candidate = base + " " + std::to_string(n);
                if (!exists(candidate)) return candidate;
            }
            return base + "_x";
        }

        bool AudioServer::wouldCreateCycleLocked(int src_idx, int dst_idx) const
        {
            if (src_idx <= 0 || src_idx >= static_cast<int>(buses_.size())) return true;
            if (dst_idx < 0 || dst_idx >= static_cast<int>(buses_.size())) return true;
            if (src_idx == dst_idx) return true;

            int cur = dst_idx;
            for (size_t step = 0; step <= buses_.size(); ++step)
            {
                if (cur == src_idx) return true;
                if (cur == 0) return false; // Reached Master safely!
                const int next = findBusIndexLocked(buses_[static_cast<size_t>(cur)].send);
                if (next < 0) return false; // Fallback to Master
                cur = next;
            }
            return true;
        }

        int AudioServer::busCount() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            return static_cast<int>(buses_.size());
        }

        int AudioServer::getBusIndex(const std::string &name) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            return findBusIndexLocked(name);
        }

        std::string AudioServer::getBusName(int bus_idx) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return {};
            return buses_[static_cast<size_t>(bus_idx)].name;
        }

        int AudioServer::addBus(const std::string &name, int at_position)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (buses_.empty())
            {
                BusState master;
                master.name = "Master";
                master.send = "";
                master.analyzer.reset(sample_rate_);
                buses_.push_back(std::move(master));
            }

            BusState bus;
            bus.name = makeUniqueBusNameLocked(name.empty() ? ("Bus " + std::to_string(buses_.size())) : name);
            bus.send = "Master";
            bus.analyzer.reset(sample_rate_);

            int pos = at_position;
            if (pos <= 0 || pos > static_cast<int>(buses_.size()))
            {
                pos = static_cast<int>(buses_.size());
            }
            buses_.insert(buses_.begin() + pos, std::move(bus));
            return pos;
        }

        bool AudioServer::removeBus(int bus_idx)
        {
            std::string removed_name;
            std::string fallback_send;
            std::vector<BusRemapCallback> cbs;

            {
                std::lock_guard<std::mutex> lock(mutex_);
                // Bus 0 ("Master") is permanent and cannot be deleted
                if (bus_idx <= 0 || bus_idx >= static_cast<int>(buses_.size())) return false;

                removed_name = buses_[static_cast<size_t>(bus_idx)].name;
                fallback_send = buses_[static_cast<size_t>(bus_idx)].send;
                if (fallback_send.empty() || fallback_send == removed_name) fallback_send = "Master";

                buses_.erase(buses_.begin() + bus_idx);
                if (findBusIndexLocked(fallback_send) < 0) fallback_send = "Master";

                // Re-target upstream buses and active voices seamlessly to the parent send bus
                for (size_t i = 1; i < buses_.size(); ++i)
                {
                    if (buses_[i].send == removed_name)
                    {
                        const int dst = findBusIndexLocked(fallback_send);
                        buses_[i].send = (dst >= 0 && !wouldCreateCycleLocked(static_cast<int>(i), dst))
                                             ? fallback_send
                                             : "Master";
                    }
                }
                for (auto &b : buses_)
                {
                    if (b.ducking.source_bus == removed_name) b.ducking.source_bus.clear();
                }
                for (auto &v : voices_)
                {
                    if (v.params.bus == removed_name) v.params.bus = fallback_send;
                    if (v.params.aux_send_bus == removed_name)
                    {
                        v.params.aux_send_bus.clear();
                        v.params.aux_send_level = 0.0f;
                    }
                }
                cbs = remap_callbacks_;
            }

            notifyBusRemapUnlocked(cbs, removed_name, fallback_send);
            return true;
        }

        bool AudioServer::moveBus(int bus_idx, int to_idx)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx <= 0 || bus_idx >= static_cast<int>(buses_.size())) return false;
            to_idx = std::clamp(to_idx, 1, static_cast<int>(buses_.size()) - 1);
            if (bus_idx == to_idx) return true;

            BusState moved = std::move(buses_[static_cast<size_t>(bus_idx)]);
            buses_.erase(buses_.begin() + bus_idx);
            buses_.insert(buses_.begin() + to_idx, std::move(moved));
            return true;
        }

        bool AudioServer::renameBus(int bus_idx, const std::string &new_name)
        {
            std::string old_name;
            std::string final_name;
            std::vector<BusRemapCallback> cbs;

            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (bus_idx <= 0 || bus_idx >= static_cast<int>(buses_.size()) || new_name.empty()) return false;

                old_name = buses_[static_cast<size_t>(bus_idx)].name;
                final_name = makeUniqueBusNameLocked(new_name, bus_idx);
                if (old_name == final_name) return true;

                buses_[static_cast<size_t>(bus_idx)].name = final_name;
                for (size_t i = 1; i < buses_.size(); ++i)
                {
                    if (buses_[i].send == old_name) buses_[i].send = final_name;
                }
                for (auto &b : buses_)
                {
                    if (b.ducking.source_bus == old_name) b.ducking.source_bus = final_name;
                }
                for (auto &snap : snapshots_)
                {
                    for (auto &be : snap.buses)
                    {
                        if (be.name == old_name) be.name = final_name;
                    }
                }
                for (auto &v : voices_)
                {
                    if (v.params.bus == old_name) v.params.bus = final_name;
                    if (v.params.aux_send_bus == old_name) v.params.aux_send_bus = final_name;
                }
                cbs = remap_callbacks_;
            }

            notifyBusRemapUnlocked(cbs, old_name, final_name);
            return true;
        }

        std::string AudioServer::getBusSend(int bus_idx) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx <= 0 || bus_idx >= static_cast<int>(buses_.size())) return {};
            return buses_[static_cast<size_t>(bus_idx)].send;
        }

        bool AudioServer::canBusSendTo(int bus_idx, const std::string &send_bus_name) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx <= 0 || bus_idx >= static_cast<int>(buses_.size())) return false;
            const int dst = findBusIndexLocked(send_bus_name);
            if (dst < 0) return false;
            return !wouldCreateCycleLocked(bus_idx, dst);
        }

        bool AudioServer::setBusSend(int bus_idx, const std::string &send_bus_name)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx <= 0 || bus_idx >= static_cast<int>(buses_.size())) return false;
            const int dst = findBusIndexLocked(send_bus_name);
            if (dst < 0 || wouldCreateCycleLocked(bus_idx, dst)) return false;
            buses_[static_cast<size_t>(bus_idx)].send = buses_[static_cast<size_t>(dst)].name;
            return true;
        }

        float AudioServer::getBusVolumeDb(int bus_idx) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return 0.0f;
            return buses_[static_cast<size_t>(bus_idx)].volume_db;
        }

        void AudioServer::setBusVolumeDb(int bus_idx, float volume_db)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return;
            buses_[static_cast<size_t>(bus_idx)].volume_db = Math::clampf(volume_db, -80.0f, 24.0f);
        }

        bool AudioServer::isBusMute(int bus_idx) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return false;
            return buses_[static_cast<size_t>(bus_idx)].mute;
        }

        void AudioServer::setBusMute(int bus_idx, bool mute)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return;
            buses_[static_cast<size_t>(bus_idx)].mute = mute;
        }

        bool AudioServer::isBusSolo(int bus_idx) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return false;
            return buses_[static_cast<size_t>(bus_idx)].solo;
        }

        void AudioServer::setBusSolo(int bus_idx, bool solo)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return;
            buses_[static_cast<size_t>(bus_idx)].solo = solo;
        }

        bool AudioServer::isBusBypassingEffects(int bus_idx) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return false;
            return buses_[static_cast<size_t>(bus_idx)].bypass_effects;
        }

        void AudioServer::setBusBypassEffects(int bus_idx, bool bypass)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return;
            buses_[static_cast<size_t>(bus_idx)].bypass_effects = bypass;
        }

        BusDuckingConfig AudioServer::getBusDucking(int bus_idx) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return BusDuckingConfig{};
            return buses_[static_cast<size_t>(bus_idx)].ducking;
        }

        void AudioServer::setBusDucking(int bus_idx, const BusDuckingConfig &config)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return;
            BusState &b = buses_[static_cast<size_t>(bus_idx)];
            BusDuckingConfig clean = config;
            if (clean.source_bus == b.name || findBusIndexLocked(clean.source_bus) < 0)
            {
                clean.source_bus.clear();
            }
            clean.threshold_db = Math::clampf(clean.threshold_db, -80.0f, 0.0f);
            clean.amount_db = Math::clampf(clean.amount_db, -60.0f, 0.0f);
            clean.attack_ms = Math::clampf(clean.attack_ms, 1.0f, 1000.0f);
            clean.release_ms = Math::clampf(clean.release_ms, 5.0f, 5000.0f);
            b.ducking = std::move(clean);
            if (b.ducking.source_bus.empty()) b.duck_env_db = 0.0f;
        }

        BusMeterSnapshot AudioServer::getBusMeter(int bus_idx) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            BusMeterSnapshot snap{};
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return snap;
            const BusState &b = buses_[static_cast<size_t>(bus_idx)];
            snap.name = b.name;
            snap.send = b.send;
            snap.volume_db = b.volume_db;
            snap.mute = b.mute;
            snap.solo = b.solo;
            snap.bypass_effects = b.bypass_effects;
            snap.peak_left_db = linearToDb(b.peak_l_lin);
            snap.peak_right_db = linearToDb(b.peak_r_lin);
            snap.rms_left_db = linearToDb(b.rms_l_lin);
            snap.rms_right_db = linearToDb(b.rms_r_lin);
            snap.duck_gain_db = b.duck_env_db;
            snap.active = (b.peak_l_lin > 1e-4f || b.peak_r_lin > 1e-4f);
            return snap;
        }

        std::vector<BusMeterSnapshot> AudioServer::getAllBusMeters() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            std::vector<BusMeterSnapshot> out;
            out.reserve(buses_.size());
            for (const auto &b : buses_)
            {
                BusMeterSnapshot s{};
                s.name = b.name;
                s.send = b.send;
                s.volume_db = b.volume_db;
                s.mute = b.mute;
                s.solo = b.solo;
                s.bypass_effects = b.bypass_effects;
                s.peak_left_db = linearToDb(b.peak_l_lin);
                s.peak_right_db = linearToDb(b.peak_r_lin);
                s.rms_left_db = linearToDb(b.rms_l_lin);
                s.rms_right_db = linearToDb(b.rms_r_lin);
                s.duck_gain_db = b.duck_env_db;
                s.active = (b.peak_l_lin > 1e-4f || b.peak_r_lin > 1e-4f);
                out.push_back(std::move(s));
            }
            return out;
        }

        //======================================================================
        // Bus Effects Chain
        //======================================================================
        int AudioServer::getBusEffectCount(int bus_idx) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return 0;
            return static_cast<int>(buses_[static_cast<size_t>(bus_idx)].effects.size());
        }

        AudioEffectType AudioServer::getBusEffectType(int bus_idx, int effect_idx) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return AudioEffectType::Amplify;
            const auto &fx = buses_[static_cast<size_t>(bus_idx)].effects;
            if (effect_idx < 0 || effect_idx >= static_cast<int>(fx.size()) || !fx[static_cast<size_t>(effect_idx)])
                return AudioEffectType::Amplify;
            return fx[static_cast<size_t>(effect_idx)]->type();
        }

        std::string AudioServer::getBusEffectName(int bus_idx, int effect_idx) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return {};
            const auto &fx = buses_[static_cast<size_t>(bus_idx)].effects;
            if (effect_idx < 0 || effect_idx >= static_cast<int>(fx.size()) || !fx[static_cast<size_t>(effect_idx)])
                return {};
            return fx[static_cast<size_t>(effect_idx)]->typeName();
        }

        bool AudioServer::isBusEffectEnabled(int bus_idx, int effect_idx) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return false;
            const auto &fx = buses_[static_cast<size_t>(bus_idx)].effects;
            if (effect_idx < 0 || effect_idx >= static_cast<int>(fx.size()) || !fx[static_cast<size_t>(effect_idx)])
                return false;
            return fx[static_cast<size_t>(effect_idx)]->enabled();
        }

        void AudioServer::setBusEffectEnabled(int bus_idx, int effect_idx, bool enabled)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return;
            auto &fx = buses_[static_cast<size_t>(bus_idx)].effects;
            if (effect_idx < 0 || effect_idx >= static_cast<int>(fx.size()) || !fx[static_cast<size_t>(effect_idx)])
                return;
            fx[static_cast<size_t>(effect_idx)]->setEnabled(enabled);
        }

        int AudioServer::addBusEffect(int bus_idx, AudioEffectPtr effect, int at_position)
        {
            if (!effect) return -1;
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return -1;

            effect->prepare(sample_rate_);
            auto &fx = buses_[static_cast<size_t>(bus_idx)].effects;
            int pos = at_position;
            if (pos < 0 || pos > static_cast<int>(fx.size())) pos = static_cast<int>(fx.size());
            fx.insert(fx.begin() + pos, std::move(effect));
            return pos;
        }

        int AudioServer::addBusEffectByType(int bus_idx, AudioEffectType type, int at_position)
        {
            return addBusEffect(bus_idx, createAudioEffect(type), at_position);
        }

        bool AudioServer::removeBusEffect(int bus_idx, int effect_idx)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return false;
            auto &fx = buses_[static_cast<size_t>(bus_idx)].effects;
            if (effect_idx < 0 || effect_idx >= static_cast<int>(fx.size())) return false;
            fx.erase(fx.begin() + effect_idx);
            return true;
        }

        bool AudioServer::moveBusEffect(int bus_idx, int effect_idx, int to_idx)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return false;
            auto &fx = buses_[static_cast<size_t>(bus_idx)].effects;
            if (effect_idx < 0 || effect_idx >= static_cast<int>(fx.size())) return false;
            to_idx = std::clamp(to_idx, 0, static_cast<int>(fx.size()) - 1);
            if (effect_idx == to_idx) return true;

            AudioEffectPtr moved = std::move(fx[static_cast<size_t>(effect_idx)]);
            fx.erase(fx.begin() + effect_idx);
            fx.insert(fx.begin() + to_idx, std::move(moved));
            return true;
        }

        void AudioServer::clearBusEffects(int bus_idx)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return;
            buses_[static_cast<size_t>(bus_idx)].effects.clear();
        }

        std::vector<EffectParamDesc> AudioServer::getBusEffectParamDescriptors(int bus_idx, int effect_idx) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return {};
            const auto &fx = buses_[static_cast<size_t>(bus_idx)].effects;
            if (effect_idx < 0 || effect_idx >= static_cast<int>(fx.size()) || !fx[static_cast<size_t>(effect_idx)])
                return {};
            return fx[static_cast<size_t>(effect_idx)]->paramDescriptors();
        }

        float AudioServer::getBusEffectParam(int bus_idx, int effect_idx, const std::string &key) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return 0.0f;
            const auto &fx = buses_[static_cast<size_t>(bus_idx)].effects;
            if (effect_idx < 0 || effect_idx >= static_cast<int>(fx.size()) || !fx[static_cast<size_t>(effect_idx)])
                return 0.0f;
            return fx[static_cast<size_t>(effect_idx)]->getParam(key);
        }

        bool AudioServer::setBusEffectParam(int bus_idx, int effect_idx, const std::string &key, float value)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return false;
            auto &fx = buses_[static_cast<size_t>(bus_idx)].effects;
            if (effect_idx < 0 || effect_idx >= static_cast<int>(fx.size()) || !fx[static_cast<size_t>(effect_idx)])
                return false;
            return fx[static_cast<size_t>(effect_idx)]->setParam(key, value);
        }

        //======================================================================
        // Two-Phase Bus Layout JSON Persistence
        //======================================================================
        void AudioServer::resetDefaultBusLayout()
        {
            std::lock_guard<std::mutex> lock(mutex_);
            buses_.clear();
            snapshots_.clear();
            active_snapshot_name_.clear();
            snapshot_transition_ = SnapshotTransition{};
            current_bus_layout_path_.clear();

            auto appendBus = [&](const char *name, const char *send, float vol_db) -> BusState &
            {
                BusState b;
                b.name = name;
                b.send = send;
                b.volume_db = vol_db;
                b.analyzer.reset(sample_rate_);
                buses_.push_back(std::move(b));
                return buses_.back();
            };

            BusState &master = appendBus("Master", "", 0.0f);
            {
                auto lim = createAudioEffect(AudioEffectType::Limiter);
                lim->setParam("ceiling_db", -0.4f);
                lim->setParam("threshold_db", -2.0f);
                lim->prepare(sample_rate_);
                master.effects.push_back(std::move(lim));
            }

            BusState &music = appendBus("Music", "Master", -1.5f);
            {
                auto eq = createAudioEffect(AudioEffectType::EQ);
                eq->setParam("low_db", 1.5f);
                eq->setParam("high_db", 1.0f);
                eq->prepare(sample_rate_);
                music.effects.push_back(std::move(eq));
            }

            BusState &sfx = appendBus("SFX", "Master", -2.0f);
            {
                auto dly = createAudioEffect(AudioEffectType::Delay);
                dly->setParam("delay_ms", 240.0f);
                dly->setParam("feedback_db", -11.0f);
                dly->setParam("pan", 0.35f);
                dly->setParam("wet", 0.22f);
                dly->prepare(sample_rate_);
                sfx.effects.push_back(std::move(dly));
            }

            BusState &ambient = appendBus("Ambient", "Master", -3.5f);
            {
                auto rev = createAudioEffect(AudioEffectType::Reverb);
                rev->setParam("room_size", 0.76f);
                rev->setParam("wet", 0.35f);
                rev->setParam("dry", 0.85f);
                rev->prepare(sample_rate_);
                ambient.effects.push_back(std::move(rev));
            }

            appendBus("UI", "Master", -2.5f);
        }

        std::string AudioServer::saveBusLayoutJson(int indent) const
        {
            using json = nlohmann::json;
            std::lock_guard<std::mutex> lock(mutex_);

            json root;
            root["version"] = 1;
            json bus_arr = json::array();

            for (size_t i = 0; i < buses_.size(); ++i)
            {
                const BusState &b = buses_[i];
                json jb;
                jb["name"] = b.name;
                jb["send"] = (i == 0) ? "" : b.send;
                jb["volume_db"] = b.volume_db;
                jb["mute"] = b.mute;
                jb["solo"] = b.solo;
                jb["bypass_effects"] = b.bypass_effects;
                if (!b.ducking.source_bus.empty())
                {
                    jb["ducking"] = json{
                        {"source_bus", b.ducking.source_bus},
                        {"threshold_db", b.ducking.threshold_db},
                        {"amount_db", b.ducking.amount_db},
                        {"attack_ms", b.ducking.attack_ms},
                        {"release_ms", b.ducking.release_ms},
                    };
                }

                json fx_arr = json::array();
                for (const auto &fx : b.effects)
                {
                    if (!fx) continue;
                    json jfx;
                    jfx["type"] = fx->typeName();
                    jfx["enabled"] = fx->enabled();
                    json jparams = json::object();
                    for (const auto &desc : fx->paramDescriptors())
                    {
                        jparams[desc.key] = fx->getParam(desc.key);
                    }
                    jfx["params"] = std::move(jparams);
                    fx_arr.push_back(std::move(jfx));
                }
                jb["effects"] = std::move(fx_arr);
                bus_arr.push_back(std::move(jb));
            }

            root["buses"] = std::move(bus_arr);
            if (!snapshots_.empty())
            {
                json snaps = json::array();
                for (const auto &snap : snapshots_)
                {
                    json js;
                    js["name"] = snap.name;
                    json sbus = json::array();
                    for (const auto &be : snap.buses)
                    {
                        json jbe;
                        jbe["name"] = be.name;
                        jbe["volume_db"] = be.volume_db;
                        jbe["mute"] = be.mute;
                        jbe["bypass_effects"] = be.bypass_effects;
                        if (!be.effects.empty())
                        {
                            json jfx_arr = json::array();
                            for (const auto &fe : be.effects)
                            {
                                json jfe;
                                jfe["type"] = fe.type;
                                jfe["enabled"] = fe.enabled;
                                json jparams = json::object();
                                for (const auto &kv : fe.params) jparams[kv.first] = kv.second;
                                jfe["params"] = std::move(jparams);
                                jfx_arr.push_back(std::move(jfe));
                            }
                            jbe["effects"] = std::move(jfx_arr);
                        }
                        sbus.push_back(std::move(jbe));
                    }
                    js["buses"] = std::move(sbus);
                    snaps.push_back(std::move(js));
                }
                root["snapshots"] = std::move(snaps);
            }
            if (!active_snapshot_name_.empty())
            {
                root["active_snapshot"] = active_snapshot_name_;
            }
            return root.dump(indent);
        }

        bool AudioServer::loadBusLayoutJson(const std::string &json_text, std::string *error)
        {
            using json = nlohmann::json;
            json root;
            try
            {
                root = json::parse(json_text);
            }
            catch (const std::exception &ex)
            {
                if (error) *error = std::string("Invalid bus layout JSON: ") + ex.what();
                return false;
            }

            if (!root.is_object() || !root.contains("buses") || !root["buses"].is_array() || root["buses"].empty())
            {
                if (error) *error = "Bus layout JSON must contain a non-empty 'buses' array";
                return false;
            }

            std::lock_guard<std::mutex> lock(mutex_);
            std::vector<BusState> new_buses;
            std::vector<std::string> desired_sends;

            //------------------------------------------------------------------
            // Phase 1: Instantiate every bus & its effect chain first (ignoring
            //          send order so forward references like Music -> SFX work!)
            //------------------------------------------------------------------
            auto buildBusFromJson = [&](const json &jb, bool force_master)
            {
                BusState b;
                b.name = force_master ? "Master" : jb.value("name", std::string("Bus"));
                // Ensure unique names across new_buses
                for (int suffix = 2;; ++suffix)
                {
                    bool dup = false;
                    for (const auto &existing : new_buses)
                    {
                        if (existing.name == b.name) { dup = true; break; }
                    }
                    if (!dup) break;
                    b.name = jb.value("name", std::string("Bus")) + " " + std::to_string(suffix);
                }

                b.send = force_master ? "" : "Master";
                b.volume_db = Math::clampf(jb.value("volume_db", 0.0f), -80.0f, 24.0f);
                b.mute = jb.value("mute", false);
                b.solo = jb.value("solo", false);
                b.bypass_effects = jb.value("bypass_effects", false);
                b.analyzer.reset(sample_rate_);
                if (jb.contains("ducking") && jb["ducking"].is_object())
                {
                    const json &jd = jb["ducking"];
                    b.ducking.source_bus = jd.value("source_bus", std::string());
                    b.ducking.threshold_db = Math::clampf(jd.value("threshold_db", -24.0f), -80.0f, 0.0f);
                    b.ducking.amount_db = Math::clampf(jd.value("amount_db", -10.0f), -60.0f, 0.0f);
                    b.ducking.attack_ms = Math::clampf(jd.value("attack_ms", 15.0f), 1.0f, 1000.0f);
                    b.ducking.release_ms = Math::clampf(jd.value("release_ms", 220.0f), 5.0f, 5000.0f);
                }

                if (jb.contains("effects") && jb["effects"].is_array())
                {
                    for (const auto &jfx : jb["effects"])
                    {
                        if (!jfx.is_object()) continue;
                        const std::string type_name = jfx.value("type", std::string());
                        AudioEffectPtr fx = createAudioEffectByName(type_name);
                        if (!fx) continue;
                        fx->setEnabled(jfx.value("enabled", true));
                        if (jfx.contains("params") && jfx["params"].is_object())
                        {
                            for (auto it = jfx["params"].begin(); it != jfx["params"].end(); ++it)
                            {
                                if (it.value().is_number())
                                {
                                    fx->setParam(it.key(), it.value().get<float>());
                                }
                            }
                        }
                        fx->prepare(sample_rate_);
                        b.effects.push_back(std::move(fx));
                    }
                }

                desired_sends.push_back(force_master ? "" : jb.value("send", std::string("Master")));
                new_buses.push_back(std::move(b));
            };

            const auto &jbus_arr = root["buses"];
            // Locate Master first if present, otherwise synthesize Master at index 0
            int master_src_idx = -1;
            for (size_t i = 0; i < jbus_arr.size(); ++i)
            {
                if (jbus_arr[i].is_object() && jbus_arr[i].value("name", std::string()) == "Master")
                {
                    master_src_idx = static_cast<int>(i);
                    break;
                }
            }

            if (master_src_idx >= 0)
            {
                buildBusFromJson(jbus_arr[static_cast<size_t>(master_src_idx)], true);
            }
            else
            {
                BusState master;
                master.name = "Master";
                master.send = "";
                master.analyzer.reset(sample_rate_);
                new_buses.push_back(std::move(master));
                desired_sends.push_back("");
            }

            for (size_t i = 0; i < jbus_arr.size(); ++i)
            {
                if (static_cast<int>(i) == master_src_idx || !jbus_arr[i].is_object()) continue;
                buildBusFromJson(jbus_arr[i], false);
            }

            buses_ = std::move(new_buses);

            //------------------------------------------------------------------
            // Phase 2: Resolve all `send` targets now that every bus exists,
            //          enforcing strict DAG cycle rejection!
            //------------------------------------------------------------------
            for (size_t i = 1; i < buses_.size(); ++i)
            {
                const std::string &target = desired_sends[i];
                const int dst = findBusIndexLocked(target);
                if (dst >= 0 && !wouldCreateCycleLocked(static_cast<int>(i), dst))
                {
                    buses_[i].send = buses_[static_cast<size_t>(dst)].name;
                }
                else
                {
                    buses_[i].send = "Master";
                }
            }

            // Validate sidechain ducking targets against the resolved bus list
            for (auto &b : buses_)
            {
                if (!b.ducking.source_bus.empty())
                {
                    if (b.ducking.source_bus == b.name || findBusIndexLocked(b.ducking.source_bus) < 0)
                    {
                        b.ducking.source_bus.clear();
                    }
                }
                b.duck_env_db = 0.0f;
            }

            // Optional Mix Snapshots
            snapshots_.clear();
            snapshot_transition_ = SnapshotTransition{};
            active_snapshot_name_.clear();
            if (root.contains("snapshots") && root["snapshots"].is_array())
            {
                for (const auto &js : root["snapshots"])
                {
                    if (!js.is_object()) continue;
                    AudioMixSnapshot snap;
                    snap.name = js.value("name", std::string());
                    if (snap.name.empty()) continue;
                    if (js.contains("buses") && js["buses"].is_array())
                    {
                        for (const auto &jbe : js["buses"])
                        {
                            if (!jbe.is_object()) continue;
                            BusSnapshotEntry be;
                            be.name = jbe.value("name", std::string());
                            if (be.name.empty()) continue;
                            be.volume_db = Math::clampf(jbe.value("volume_db", 0.0f), -80.0f, 24.0f);
                            be.mute = jbe.value("mute", false);
                            be.bypass_effects = jbe.value("bypass_effects", false);
                            if (jbe.contains("effects") && jbe["effects"].is_array())
                            {
                                for (const auto &jfe : jbe["effects"])
                                {
                                    if (!jfe.is_object()) continue;
                                    EffectSnapshotEntry fe;
                                    fe.type = jfe.value("type", std::string());
                                    fe.enabled = jfe.value("enabled", true);
                                    if (jfe.contains("params") && jfe["params"].is_object())
                                    {
                                        for (auto it = jfe["params"].begin(); it != jfe["params"].end(); ++it)
                                        {
                                            if (it.value().is_number())
                                                fe.params.emplace_back(it.key(), it.value().get<float>());
                                        }
                                    }
                                    be.effects.push_back(std::move(fe));
                                }
                            }
                            snap.buses.push_back(std::move(be));
                        }
                    }
                    snapshots_.push_back(std::move(snap));
                }
            }
            if (root.contains("active_snapshot") && root["active_snapshot"].is_string())
            {
                active_snapshot_name_ = root["active_snapshot"].get<std::string>();
            }

            // Ensure active voices point to valid buses (fallback to Master if removed)
            for (auto &v : voices_)
            {
                if (findBusIndexLocked(v.params.bus) < 0) v.params.bus = "Master";
                if (!v.params.aux_send_bus.empty() && findBusIndexLocked(v.params.aux_send_bus) < 0)
                {
                    v.params.aux_send_bus.clear();
                    v.params.aux_send_level = 0.0f;
                }
            }

            return true;
        }

        bool AudioServer::saveBusLayoutFile(const std::string &path, std::string *error) const
        {
            std::ofstream ofs(path, std::ios::binary);
            if (!ofs)
            {
                if (error) *error = "Failed to open bus layout file for writing: " + path;
                return false;
            }
            const std::string text = saveBusLayoutJson(2);
            ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
            return ofs.good();
        }

        bool AudioServer::loadBusLayoutFile(const std::string &path, std::string *error)
        {
            std::string text;
            if (!ResourceIO::readFileText(path, text))
            {
                if (error) *error = "Failed to read bus layout file: " + path;
                return false;
            }
            if (!loadBusLayoutJson(text, error)) return false;
            std::lock_guard<std::mutex> lock(mutex_);
            current_bus_layout_path_ = path;
            return true;
        }

        std::string AudioServer::busLayoutPath() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            return current_bus_layout_path_;
        }

        void AudioServer::setBusLayoutPath(const std::string &path)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            current_bus_layout_path_ = path;
        }

        //======================================================================
        // Mix Snapshots & Smooth Transitions
        //======================================================================
        AudioMixSnapshot AudioServer::captureSnapshotLocked(const std::string &name) const
        {
            AudioMixSnapshot snap;
            snap.name = name;
            snap.buses.reserve(buses_.size());
            for (const auto &b : buses_)
            {
                BusSnapshotEntry be;
                be.name = b.name;
                be.volume_db = b.volume_db;
                be.mute = b.mute;
                be.bypass_effects = b.bypass_effects;
                for (const auto &fx : b.effects)
                {
                    if (!fx) continue;
                    EffectSnapshotEntry fe;
                    fe.type = fx->typeName();
                    fe.enabled = fx->enabled();
                    for (const auto &d : fx->paramDescriptors())
                    {
                        fe.params.emplace_back(d.key, fx->getParam(d.key));
                    }
                    be.effects.push_back(std::move(fe));
                }
                snap.buses.push_back(std::move(be));
            }
            return snap;
        }

        void AudioServer::applySnapshotInterpolatedLocked(const AudioMixSnapshot &from,
                                                          const AudioMixSnapshot &to,
                                                          float t)
        {
            const float u = Math::clampf(t, 0.0f, 1.0f);
            auto findBusEntry = [](const AudioMixSnapshot &s, const std::string &bus_name) -> const BusSnapshotEntry * {
                for (const auto &be : s.buses)
                    if (be.name == bus_name) return &be;
                return nullptr;
            };

            for (auto &b : buses_)
            {
                const BusSnapshotEntry *te = findBusEntry(to, b.name);
                if (!te) continue;
                const BusSnapshotEntry *fe = findBusEntry(from, b.name);

                const float v0 = fe ? (fe->mute ? -60.0f : fe->volume_db) : (b.mute ? -60.0f : b.volume_db);
                const float v1 = te->mute ? -60.0f : te->volume_db;
                const bool m0 = fe ? fe->mute : b.mute;
                const bool m1 = te->mute;

                if (u >= 1.0f)
                {
                    b.volume_db = te->volume_db;
                    b.mute = te->mute;
                    b.bypass_effects = te->bypass_effects;
                }
                else
                {
                    // Click-free mute transitions: unmute immediately to fade up, mute only at end of fade down.
                    b.volume_db = v0 + (v1 - v0) * u;
                    if (m0 && !m1) b.mute = false;
                    else if (!m0 && m1) b.mute = false;
                    else b.mute = m1;
                    b.bypass_effects = (u >= 0.5f) ? te->bypass_effects : (fe ? fe->bypass_effects : b.bypass_effects);
                }

                for (size_t ei = 0; ei < b.effects.size() && ei < te->effects.size(); ++ei)
                {
                    auto &fx = b.effects[ei];
                    const auto &tfe = te->effects[ei];
                    if (!fx || fx->typeName() != tfe.type) continue;
                    const EffectSnapshotEntry *ffe = (fe && ei < fe->effects.size() && fe->effects[ei].type == tfe.type)
                                                         ? &fe->effects[ei]
                                                         : nullptr;
                    fx->setEnabled((u >= 0.5f || !ffe) ? tfe.enabled : ffe->enabled);
                    for (const auto &kv : tfe.params)
                    {
                        float p0 = fx->getParam(kv.first);
                        if (ffe)
                        {
                            for (const auto &fkv : ffe->params)
                            {
                                if (fkv.first == kv.first) { p0 = fkv.second; break; }
                            }
                        }
                        fx->setParam(kv.first, p0 + (kv.second - p0) * u);
                    }
                }
            }
        }

        void AudioServer::advanceSnapshotTransitionLocked(float dt_seconds)
        {
            if (!snapshot_transition_.active || dt_seconds <= 0.0f) return;
            snapshot_transition_.elapsed += dt_seconds;
            const float dur = std::max(1e-5f, snapshot_transition_.duration);
            const float t = Math::clampf(snapshot_transition_.elapsed / dur, 0.0f, 1.0f);
            applySnapshotInterpolatedLocked(snapshot_transition_.from, snapshot_transition_.to, t);
            if (t >= 1.0f)
            {
                snapshot_transition_.active = false;
            }
        }

        void AudioServer::saveSnapshot(const std::string &name)
        {
            if (name.empty()) return;
            std::lock_guard<std::mutex> lock(mutex_);
            AudioMixSnapshot snap = captureSnapshotLocked(name);
            for (auto &existing : snapshots_)
            {
                if (existing.name == name)
                {
                    existing = std::move(snap);
                    active_snapshot_name_ = name;
                    return;
                }
            }
            snapshots_.push_back(std::move(snap));
            active_snapshot_name_ = name;
        }

        bool AudioServer::removeSnapshot(const std::string &name)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto it = snapshots_.begin(); it != snapshots_.end(); ++it)
            {
                if (it->name == name)
                {
                    snapshots_.erase(it);
                    if (active_snapshot_name_ == name) active_snapshot_name_.clear();
                    if (snapshot_transition_.active && snapshot_transition_.target_name == name)
                        snapshot_transition_.active = false;
                    return true;
                }
            }
            return false;
        }

        bool AudioServer::hasSnapshot(const std::string &name) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto &s : snapshots_)
                if (s.name == name) return true;
            return false;
        }

        std::vector<std::string> AudioServer::snapshotNames() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            std::vector<std::string> out;
            out.reserve(snapshots_.size());
            for (const auto &s : snapshots_) out.push_back(s.name);
            return out;
        }

        bool AudioServer::getSnapshot(const std::string &name, AudioMixSnapshot &out) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto &s : snapshots_)
            {
                if (s.name == name) { out = s; return true; }
            }
            return false;
        }

        void AudioServer::setSnapshot(const AudioMixSnapshot &snapshot)
        {
            if (snapshot.name.empty()) return;
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto &existing : snapshots_)
            {
                if (existing.name == snapshot.name) { existing = snapshot; return; }
            }
            snapshots_.push_back(snapshot);
        }

        bool AudioServer::applySnapshot(const std::string &name, float fade_seconds)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const AudioMixSnapshot *target = nullptr;
            for (const auto &s : snapshots_)
            {
                if (s.name == name) { target = &s; break; }
            }
            if (!target) return false;

            AudioMixSnapshot from = captureSnapshotLocked(active_snapshot_name_);
            active_snapshot_name_ = name;
            if (fade_seconds <= 1e-4f)
            {
                snapshot_transition_.active = false;
                applySnapshotInterpolatedLocked(from, *target, 1.0f);
                return true;
            }

            snapshot_transition_.active = true;
            snapshot_transition_.target_name = name;
            snapshot_transition_.from = std::move(from);
            snapshot_transition_.to = *target;
            snapshot_transition_.elapsed = 0.0f;
            snapshot_transition_.duration = fade_seconds;
            return true;
        }

        std::string AudioServer::activeSnapshotName() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            return active_snapshot_name_;
        }

        bool AudioServer::isSnapshotTransitioning() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            return snapshot_transition_.active;
        }

        float AudioServer::snapshotTransitionProgress() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!snapshot_transition_.active) return 1.0f;
            return Math::clampf(snapshot_transition_.elapsed / std::max(1e-5f, snapshot_transition_.duration), 0.0f, 1.0f);
        }

        void AudioServer::advanceTransitions(float dt_seconds)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            advanceSnapshotTransitionLocked(dt_seconds);
        }

        void AudioServer::addBusRemapCallback(BusRemapCallback cb)
        {
            if (!cb) return;
            std::lock_guard<std::mutex> lock(mutex_);
            remap_callbacks_.push_back(std::move(cb));
        }

        void AudioServer::clearBusRemapCallbacks()
        {
            std::lock_guard<std::mutex> lock(mutex_);
            remap_callbacks_.clear();
        }

        void AudioServer::notifyBusRemapUnlocked(const std::vector<BusRemapCallback> &cbs,
                                                 const std::string &old_name,
                                                 const std::string &new_name)
        {
            for (const auto &cb : cbs)
            {
                if (cb) cb(old_name, new_name);
            }
        }

        //======================================================================
        // Listeners
        //======================================================================
        void AudioServer::setListener2D(const Listener2DState &state)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            listener_2d_ = state;
        }

        Listener2DState AudioServer::listener2D() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            return listener_2d_;
        }

        void AudioServer::setListener3D(const Listener3DState &state)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            listener_3d_ = state;
            if (Math::lengthSquared(listener_3d_.forward) > 1e-6f)
                listener_3d_.forward = Math::normalize(listener_3d_.forward);
            else
                listener_3d_.forward = Math::Vec3(0.0f, 0.0f, -1.0f);

            if (Math::lengthSquared(listener_3d_.up) > 1e-6f)
                listener_3d_.up = Math::normalize(listener_3d_.up);
            else
                listener_3d_.up = Math::Vec3(0.0f, 1.0f, 0.0f);

            Math::Vec3 right = Math::cross(listener_3d_.forward, listener_3d_.up);
            if (Math::lengthSquared(right) > 1e-6f)
                listener_3d_.right = Math::normalize(right);
            else if (Math::lengthSquared(state.right) > 1e-6f)
                listener_3d_.right = Math::normalize(state.right);
            else
                listener_3d_.right = Math::Vec3(1.0f, 0.0f, 0.0f);
        }

        Listener3DState AudioServer::listener3D() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            return listener_3d_;
        }

        //======================================================================
        // Voice Control
        //======================================================================
        VoiceId AudioServer::play(const AudioStreamPtr &stream, const VoiceParams &params)
        {
            if (!stream) return kInvalidVoiceId;
            AudioStreamPlaybackPtr pb = stream->instantiatePlayback();
            if (!pb) return kInvalidVoiceId;

            pb->setLoop(params.loop);
            pb->start(params.start_offset_sec);

            std::lock_guard<std::mutex> lock(mutex_);
            VoiceState v;
            v.id = next_voice_id_++;
            v.stream = stream;
            v.playback = std::move(pb);
            v.params = params;
            if (findBusIndexLocked(v.params.bus) < 0) v.params.bus = "Master";
            const VoiceId id = v.id;
            voices_.push_back(std::move(v));
            return id;
        }

        void AudioServer::stop(VoiceId voice_id)
        {
            if (voice_id == kInvalidVoiceId) return;
            std::lock_guard<std::mutex> lock(mutex_);
            voices_.erase(std::remove_if(voices_.begin(), voices_.end(),
                                         [voice_id](const VoiceState &v) { return v.id == voice_id; }),
                          voices_.end());
        }

        void AudioServer::stopAll()
        {
            std::lock_guard<std::mutex> lock(mutex_);
            voices_.clear();
        }

        bool AudioServer::isPlaying(VoiceId voice_id, double *position_sec) const
        {
            if (voice_id == kInvalidVoiceId) return false;
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto &v : voices_)
            {
                if (v.id != voice_id) continue;
                if (!v.playback || !v.playback->isPlaying()) return false;
                if (position_sec) *position_sec = v.playback->playbackPosition();
                return true;
            }
            return false;
        }

        void AudioServer::setPaused(VoiceId voice_id, bool paused)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto &v : voices_)
            {
                if (v.id == voice_id) { v.params.paused = paused; return; }
            }
        }

        bool AudioServer::isPaused(VoiceId voice_id) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto &v : voices_)
            {
                if (v.id == voice_id) return v.params.paused;
            }
            return false;
        }

        void AudioServer::seek(VoiceId voice_id, double position_sec)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto &v : voices_)
            {
                if (v.id == voice_id && v.playback)
                {
                    v.playback->seek(position_sec);
                    return;
                }
            }
        }

        double AudioServer::playbackPosition(VoiceId voice_id) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto &v : voices_)
            {
                if (v.id == voice_id && v.playback) return v.playback->playbackPosition();
            }
            return 0.0;
        }

        uint64_t AudioServer::voiceLoopCount(VoiceId voice_id) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto &v : voices_)
            {
                if (v.id == voice_id && v.playback) return v.playback->loopCount();
            }
            return 0;
        }

        bool AudioServer::updateVoiceParams(VoiceId voice_id, const VoiceParams &params, double seek_sec)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto &v : voices_)
            {
                if (v.id == voice_id)
                {
                    if (!v.playback || !v.playback->isPlaying()) return false;
                    v.params = params;
                    if (findBusIndexLocked(v.params.bus) < 0) v.params.bus = "Master";
                    v.playback->setLoop(params.loop);
                    if (seek_sec >= 0.0) v.playback->seek(seek_sec);
                    return true;
                }
            }
            return false;
        }

        bool AudioServer::getVoiceParams(VoiceId voice_id, VoiceParams &out_params) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto &v : voices_)
            {
                if (v.id == voice_id)
                {
                    out_params = v.params;
                    return true;
                }
            }
            return false;
        }

        void AudioServer::setVoiceBus(VoiceId voice_id, const std::string &bus_name)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const int idx = findBusIndexLocked(bus_name);
            const std::string resolved = (idx >= 0) ? buses_[static_cast<size_t>(idx)].name : "Master";
            for (auto &v : voices_)
            {
                if (v.id == voice_id) { v.params.bus = resolved; return; }
            }
        }

        void AudioServer::setVoiceVolumeDb(VoiceId voice_id, float volume_db)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto &v : voices_)
            {
                if (v.id == voice_id) { v.params.volume_db = volume_db; return; }
            }
        }

        void AudioServer::setVoicePitchScale(VoiceId voice_id, float pitch_scale)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto &v : voices_)
            {
                if (v.id == voice_id) { v.params.pitch_scale = Math::clampf(pitch_scale, 0.05f, 8.0f); return; }
            }
        }

        void AudioServer::setVoiceLoop(VoiceId voice_id, bool loop)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto &v : voices_)
            {
                if (v.id == voice_id)
                {
                    v.params.loop = loop;
                    if (v.playback) v.playback->setLoop(loop);
                    return;
                }
            }
        }

        void AudioServer::setVoicePosition3D(VoiceId voice_id, const Math::Vec3 &pos, const Math::Vec3 &vel)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto &v : voices_)
            {
                if (v.id == voice_id)
                {
                    v.params.position_3d = pos;
                    v.params.velocity_3d = vel;
                    return;
                }
            }
        }

        void AudioServer::setVoicePosition2D(VoiceId voice_id, const Math::Vec2 &pos)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto &v : voices_)
            {
                if (v.id == voice_id)
                {
                    v.params.position_2d = pos;
                    return;
                }
            }
        }

        uint32_t AudioServer::activeVoiceCount() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (suspendedLocked()) return 0;
            uint32_t n = 0;
            for (const auto &v : voices_)
            {
                if (v.playback && v.playback->isPlaying() && !v.params.paused) ++n;
            }
            return n;
        }

        //======================================================================
        // Spectrum Queries
        //======================================================================
        SpectrumSnapshot AudioServer::busSpectrum(int bus_idx) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return SpectrumSnapshot{};
            return buses_[static_cast<size_t>(bus_idx)].analyzer.snapshot();
        }

        SpectrumSnapshot AudioServer::busSpectrumByName(const std::string &bus_name) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            int idx = findBusIndexLocked(bus_name);
            if (idx < 0) idx = 0;
            if (buses_.empty()) return SpectrumSnapshot{};
            return buses_[static_cast<size_t>(idx)].analyzer.snapshot();
        }

        float AudioServer::busMagnitudeForFrequencyRange(int bus_idx, float hz_begin, float hz_end, int mode) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return 0.0f;
            return buses_[static_cast<size_t>(bus_idx)].analyzer.magnitudeForFrequencyRange(hz_begin, hz_end, mode);
        }

        //======================================================================
        // Mixing Core (Topological Bus DAG + Strict Solo + 1D/2D/3D Spatial)
        //======================================================================
        bool AudioServer::isDirectVoiceAudibleLocked(int bus_idx, bool any_solo) const
        {
            if (bus_idx < 0 || bus_idx >= static_cast<int>(buses_.size())) return false;
            bool hit_solo = false;
            int cur = bus_idx;
            for (size_t guard = 0; guard <= buses_.size(); ++guard)
            {
                const BusState &b = buses_[static_cast<size_t>(cur)];
                if (b.mute) return false;
                if (b.solo) hit_solo = true;
                if (cur == 0) break;
                const int next = findBusIndexLocked(b.send);
                cur = (next >= 0) ? next : 0;
            }
            return any_solo ? hit_solo : true;
        }

        void AudioServer::computeVoiceSpatialLocked(const VoiceState &v,
                                                    float &out_gain_l,
                                                    float &out_gain_r,
                                                    float &out_pitch_mult,
                                                    float &out_lpf_alpha) const
        {
            const VoiceParams &p = v.params;
            const float base_gain = dbToLinear(p.volume_db);
            out_pitch_mult = 1.0f;
            out_lpf_alpha = 1.0f; // 1.0 == all-pass (no HF roll-off)

            if (p.spatial_mode == VoiceSpatialMode::Global)
            {
                float pl = 1.0f, pr = 1.0f;
                equalPowerPanGains(p.pan, pl, pr);
                // Normalise centre (pan==0) to unity per channel for stereo music streams!
                constexpr float kInvCenter = 1.41421356237f;
                out_gain_l = base_gain * pl * kInvCenter;
                out_gain_r = base_gain * pr * kInvCenter;
                return;
            }

            if (p.spatial_mode == VoiceSpatialMode::Spatial2D)
            {
                const Math::Vec2 delta = p.position_2d - listener_2d_.position;
                const float dist = Math::length(delta);
                const float max_d = std::max(1.0f, p.max_distance_2d);
                if (dist >= max_d)
                {
                    out_gain_l = out_gain_r = 0.0f;
                    return;
                }
                const float norm = Math::clampf(1.0f - dist / max_d, 0.0f, 1.0f);
                const float att = std::pow(norm, std::max(0.05f, p.attenuation_2d));
                const float pan_range = std::max(1.0f, listener_2d_.pan_range);
                const float pan = Math::clampf((delta.x / pan_range) * p.panning_strength_2d, -1.0f, 1.0f);
                float pl = 0.7071f, pr = 0.7071f;
                equalPowerPanGains(pan, pl, pr);
                out_gain_l = base_gain * att * pl * 1.41421356237f;
                out_gain_r = base_gain * att * pr * 1.41421356237f;
                return;
            }

            //------------------------------------------------------------------
            // Spatial3D (Godot AudioStreamPlayer3D model)
            //------------------------------------------------------------------
            const Math::Vec3 rel = p.position_3d - listener_3d_.position;
            const float dist = Math::length(rel);
            if (p.max_distance_3d > 0.0f && dist >= p.max_distance_3d)
            {
                out_gain_l = out_gain_r = 0.0f;
                return;
            }

            const float unit = std::max(0.05f, p.unit_size);
            float dist_gain = 1.0f;
            switch (p.attenuation_model)
            {
            case AttenuationModel::InverseDistance:
                dist_gain = unit / std::max(unit * 0.1f, dist);
                break;
            case AttenuationModel::InverseSquareDistance:
            {
                const float u2 = unit * unit;
                dist_gain = u2 / std::max(u2 * 0.01f, dist * dist);
                break;
            }
            case AttenuationModel::Logarithmic:
            {
                const float ratio = std::max(1.0f, dist / unit);
                dist_gain = dbToLinear(-20.0f * std::max(0.05f, p.attenuation_exponent) * std::log10(ratio));
                break;
            }
            case AttenuationModel::Disabled:
                dist_gain = 1.0f;
                break;
            }

            // Smooth cosine fade near explicit max_distance_3d boundary
            if (p.max_distance_3d > 0.0f)
            {
                const float edge = Math::clampf(1.0f - dist / p.max_distance_3d, 0.0f, 1.0f);
                dist_gain *= std::sqrt(edge);
            }

            const float max_lin = dbToLinear(p.max_db);
            dist_gain = std::min(dist_gain, max_lin);

            // Azimuthal equal-power stereo panning
            float pan = 0.0f;
            Math::Vec3 dir_from_listener(0.0f, 0.0f, -1.0f);
            if (dist > 1e-4f)
            {
                dir_from_listener = rel * (1.0f / dist);
                const float azimuth = Math::dot(dir_from_listener, listener_3d_.right);
                pan = Math::clampf(azimuth * p.panning_strength_3d, -1.0f, 1.0f);
            }
            float pl = 0.70710678f, pr = 0.70710678f;
            equalPowerPanGains(pan, pl, pr);

            // Optional directional emission cone
            float cone_gain = 1.0f;
            if (p.emission_angle_enabled && dist > 1e-4f && Math::lengthSquared(p.forward_3d) > 1e-6f)
            {
                const Math::Vec3 src_fwd = Math::normalize(p.forward_3d);
                const Math::Vec3 to_listener = -dir_from_listener;
                const float cos_ang = Math::clampf(Math::dot(src_fwd, to_listener), -1.0f, 1.0f);
                const float ang_deg = Math::toDegrees(std::acos(cos_ang));
                if (ang_deg > p.emission_angle_degrees)
                {
                    const float t = Math::clampf((ang_deg - p.emission_angle_degrees) /
                                                     std::max(5.0f, 180.0f - p.emission_angle_degrees),
                                                 0.0f, 1.0f);
                    cone_gain = 1.0f + (dbToLinear(p.emission_angle_filter_attenuation_db) - 1.0f) * t;
                }
            }

            // Distance-dependent high-frequency air absorption one-pole cutoff
            if (dist > unit && p.attenuation_filter_db < -0.5f)
            {
                const float dist_t = Math::clampf((dist - unit) / (unit * 6.0f), 0.0f, 1.0f);
                const float nyq = 0.45f * static_cast<float>(sample_rate_);
                const float cutoff = nyq + (Math::clampf(p.attenuation_filter_cutoff_hz, 400.0f, nyq) - nyq) * dist_t;
                const float rc = 1.0f / (2.0f * Math::PI * std::max(100.0f, cutoff));
                const float dt = 1.0f / static_cast<float>(sample_rate_);
                out_lpf_alpha = Math::clampf(dt / (rc + dt), 0.05f, 1.0f);
            }

            // 3D acoustic occlusion (gain attenuation + log-frequency low-pass muffling)
            const float occ = Math::clampf(p.occlusion_factor, 0.0f, 1.0f);
            float occ_gain = 1.0f;
            if (occ > 1e-4f)
            {
                occ_gain = dbToLinear(Math::clampf(p.occlusion_damp_db, -60.0f, 0.0f) * occ);
                const float nyq = 0.45f * static_cast<float>(sample_rate_);
                const float target_hz = Math::clampf(p.occlusion_cutoff_hz, 150.0f, nyq);
                const float cutoff = nyq * std::pow(target_hz / nyq, occ);
                const float rc = 1.0f / (2.0f * Math::PI * std::max(80.0f, cutoff));
                const float dt = 1.0f / static_cast<float>(sample_rate_);
                const float occ_alpha = Math::clampf(dt / (rc + dt), 0.015f, 1.0f);
                out_lpf_alpha = std::min(out_lpf_alpha, occ_alpha);
            }

            // Radial Doppler frequency shift
            if (p.doppler_tracking != DopplerTracking::Disabled && dist > 1e-3f)
            {
                const Math::Vec3 to_listener = -dir_from_listener;
                const float scale = Math::clampf(p.doppler_scale, 0.0f, 4.0f);
                const float v_src_approach = Math::dot(p.velocity_3d, to_listener) * scale;
                const float v_lis_approach = Math::dot(listener_3d_.velocity, dir_from_listener) * scale;
                const float c = kSpeedOfSoundMetersPerSec;
                const float num = std::clamp(c + v_lis_approach, c * 0.25f, c * 2.5f);
                const float den = std::clamp(c - v_src_approach, c * 0.25f, c * 2.5f);
                out_pitch_mult = Math::clampf(num / den, 0.5f, 2.0f);
            }

            const float total = base_gain * dist_gain * cone_gain * occ_gain;
            out_gain_l = total * pl;
            out_gain_r = total * pr;
        }

        void AudioServer::mixBlockLocked(StereoFrame *out_frames, uint32_t frame_count, bool ignore_simulation_suspend)
        {
            if (!out_frames || frame_count == 0) return;

            const bool blocked = suspended_ || (!ignore_simulation_suspend && simulation_suspended_ && !preview_monitor_);
            if (blocked || buses_.empty())
            {
                std::memset(out_frames, 0, sizeof(StereoFrame) * frame_count);
                return;
            }

            const float block_dt = static_cast<float>(frame_count) / static_cast<float>(std::max<uint32_t>(1u, sample_rate_));
            advanceSnapshotTransitionLocked(block_dt);

            if (voice_scratch_.size() < frame_count)
            {
                voice_scratch_.resize(frame_count);
            }

            const size_t bus_count = buses_.size();
            bool any_solo = false;
            for (size_t b = 0; b < bus_count; ++b)
            {
                if (buses_[b].solo) any_solo = true;
                buses_[b].mix_buffer.assign(frame_count, StereoFrame{});
            }

            //------------------------------------------------------------------
            // Step 1: Render active voices into their target bus direct buffers
            //------------------------------------------------------------------
            for (size_t vi = 0; vi < voices_.size();)
            {
                VoiceState &v = voices_[vi];
                if (!v.playback || !v.playback->isPlaying())
                {
                    voices_.erase(voices_.begin() + static_cast<ptrdiff_t>(vi));
                    continue;
                }
                if (v.params.paused)
                {
                    ++vi;
                    continue;
                }

                int bus_idx = findBusIndexLocked(v.params.bus);
                if (bus_idx < 0) bus_idx = 0;

                float raw_l = 0.0f, raw_r = 0.0f, doppler_pitch = 1.0f, lpf_alpha = 1.0f;
                computeVoiceSpatialLocked(v, raw_l, raw_r, doppler_pitch, lpf_alpha);
                float target_l = raw_l, target_r = raw_r;
                if (!isDirectVoiceAudibleLocked(bus_idx, any_solo))
                {
                    target_l = 0.0f;
                    target_r = 0.0f;
                }

                int aux_bus_idx = -1;
                float target_aux_l = 0.0f, target_aux_r = 0.0f;
                if (!v.params.aux_send_bus.empty() && v.params.aux_send_level > 1e-4f)
                {
                    const int cand = findBusIndexLocked(v.params.aux_send_bus);
                    if (cand >= 0 && cand != bus_idx)
                    {
                        aux_bus_idx = cand;
                        if (isDirectVoiceAudibleLocked(aux_bus_idx, any_solo))
                        {
                            const float aux_w = Math::clampf(v.params.aux_send_level, 0.0f, 2.0f);
                            target_aux_l = raw_l * aux_w;
                            target_aux_r = raw_r * aux_w;
                        }
                    }
                }

                // Fresh voices start immediately at target gain so ultra-short SFX (e.g. 8ms)
                // retain 100% energy regardless of callback block size (64..2048 frames)!
                if (!v.gain_initialized)
                {
                    v.prev_gain_l = target_l;
                    v.prev_gain_r = target_r;
                    v.prev_aux_gain_l = target_aux_l;
                    v.prev_aux_gain_r = target_aux_r;
                    v.gain_initialized = true;
                }

                const float effective_pitch =
                    Math::clampf(v.params.pitch_scale * doppler_pitch * playback_speed_scale_, 0.05f, 8.0f);
                const uint32_t got = v.playback->mix(voice_scratch_.data(), frame_count, sample_rate_, effective_pitch);

                const bool has_direct = (target_l > 1e-7f || target_r > 1e-7f ||
                                         v.prev_gain_l > 1e-7f || v.prev_gain_r > 1e-7f);
                const bool has_aux = (aux_bus_idx >= 0) &&
                                     (target_aux_l > 1e-7f || target_aux_r > 1e-7f ||
                                      v.prev_aux_gain_l > 1e-7f || v.prev_aux_gain_r > 1e-7f);

                if (got > 0 && (has_direct || has_aux))
                {
                    auto &dst = buses_[static_cast<size_t>(bus_idx)].mix_buffer;
                    auto *aux_dst = (has_aux && aux_bus_idx >= 0) ? &buses_[static_cast<size_t>(aux_bus_idx)].mix_buffer : nullptr;
                    const uint32_t ramp_len = std::min<uint32_t>(got, 64u);
                    const float inv_ramp = (ramp_len > 0) ? (1.0f / static_cast<float>(ramp_len)) : 1.0f;
                    const bool is_3d = (v.params.spatial_mode == VoiceSpatialMode::Spatial3D);
                    const bool use_lpf = (is_3d && lpf_alpha < 0.995f);

                    for (uint32_t i = 0; i < got; ++i)
                    {
                        const float t = (i < ramp_len) ? (static_cast<float>(i + 1) * inv_ramp) : 1.0f;
                        const float gl = v.prev_gain_l + (target_l - v.prev_gain_l) * t;
                        const float gr = v.prev_gain_r + (target_r - v.prev_gain_r) * t;

                        StereoFrame s = voice_scratch_[i];
                        if (is_3d)
                        {
                            // Downmix stereo source to point-source scalar before 3D azimuthal panning
                            // so single-sided stereo clips pan symmetrically from left ear to right ear!
                            const float mono = 0.5f * (s.left + s.right);
                            s = {mono, mono};
                        }
                        if (use_lpf)
                        {
                            v.lpf_state_l += lpf_alpha * (s.left - v.lpf_state_l);
                            v.lpf_state_r += lpf_alpha * (s.right - v.lpf_state_r);
                            s = {v.lpf_state_l, v.lpf_state_r};
                        }

                        if (has_direct)
                        {
                            dst[i].left += s.left * gl;
                            dst[i].right += s.right * gr;
                        }
                        if (aux_dst)
                        {
                            const float agl = v.prev_aux_gain_l + (target_aux_l - v.prev_aux_gain_l) * t;
                            const float agr = v.prev_aux_gain_r + (target_aux_r - v.prev_aux_gain_r) * t;
                            (*aux_dst)[i].left += s.left * agl;
                            (*aux_dst)[i].right += s.right * agr;
                        }
                    }
                }

                v.prev_gain_l = target_l;
                v.prev_gain_r = target_r;
                v.prev_aux_gain_l = target_aux_l;
                v.prev_aux_gain_r = target_aux_r;

                if (!v.playback->isPlaying())
                {
                    voices_.erase(voices_.begin() + static_cast<ptrdiff_t>(vi));
                }
                else
                {
                    ++vi;
                }
            }

            //------------------------------------------------------------------
            // Step 2: Topological sort of bus DAG (deepest leaf buses -> Master)
            //------------------------------------------------------------------
            std::vector<int> send_idx(bus_count, -1);
            std::vector<int> depth(bus_count, 0);
            for (size_t i = 1; i < bus_count; ++i)
            {
                int dst = findBusIndexLocked(buses_[i].send);
                if (dst < 0 || dst == static_cast<int>(i)) dst = 0;
                send_idx[i] = dst;
            }

            for (size_t i = 1; i < bus_count; ++i)
            {
                int d = 0;
                int cur = static_cast<int>(i);
                while (cur > 0 && d <= static_cast<int>(bus_count))
                {
                    cur = send_idx[static_cast<size_t>(cur)];
                    ++d;
                }
                depth[i] = d;
            }

            std::vector<size_t> topo_order(bus_count);
            std::iota(topo_order.begin(), topo_order.end(), 0);
            std::stable_sort(topo_order.begin(), topo_order.end(),
                             [&](size_t a, size_t b) { return depth[a] > depth[b]; });

            // Mark which buses carry soloed signal (either self/ancestor solo or downstream of a solo bus)
            std::vector<bool> bus_passes_solo(bus_count, true);
            if (any_solo)
            {
                std::fill(bus_passes_solo.begin(), bus_passes_solo.end(), false);
                for (size_t idx : topo_order)
                {
                    if (isDirectVoiceAudibleLocked(static_cast<int>(idx), true))
                    {
                        bus_passes_solo[idx] = true;
                    }
                    if (bus_passes_solo[idx] && idx > 0 && !buses_[idx].mute)
                    {
                        const int dst = send_idx[idx];
                        if (dst >= 0) bus_passes_solo[static_cast<size_t>(dst)] = true;
                    }
                }
            }

            //------------------------------------------------------------------
            // Step 3: Process effects, volume, metering, FFT, and cascade Send!
            //------------------------------------------------------------------
            std::vector<bool> bus_processed(bus_count, false);
            for (size_t idx : topo_order)
            {
                BusState &b = buses_[idx];
                auto &buf = b.mix_buffer;

                if (b.mute || (any_solo && !bus_passes_solo[idx]))
                {
                    std::fill(buf.begin(), buf.end(), StereoFrame{});
                    b.peak_l_lin *= 0.7f;
                    b.peak_r_lin *= 0.7f;
                    b.rms_l_lin = 0.0f;
                    b.rms_r_lin = 0.0f;
                    b.duck_env_db *= 0.8f;
                    if (std::abs(b.duck_env_db) < 0.05f) b.duck_env_db = 0.0f;
                    b.analyzer.pushFrames(buf.data(), frame_count, sample_rate_);
                    bus_processed[idx] = true;
                    continue;
                }

                if (!b.bypass_effects)
                {
                    for (auto &fx : b.effects)
                    {
                        if (fx && fx->enabled())
                        {
                            fx->process(buf.data(), frame_count, sample_rate_);
                        }
                    }
                }

                // Optional sidechain auto-ducking triggered by `b.ducking.source_bus`
                if (!b.ducking.source_bus.empty())
                {
                    const int sc_idx = findBusIndexLocked(b.ducking.source_bus);
                    float target_duck_db = 0.0f;
                    if (sc_idx >= 0 && sc_idx != static_cast<int>(idx) && !buses_[static_cast<size_t>(sc_idx)].mute)
                    {
                        const BusState &sc = buses_[static_cast<size_t>(sc_idx)];
                        float sc_rms = 0.0f;
                        if (bus_processed[static_cast<size_t>(sc_idx)])
                        {
                            sc_rms = std::sqrt(0.5f * (sc.rms_l_lin * sc.rms_l_lin + sc.rms_r_lin * sc.rms_r_lin));
                        }
                        else
                        {
                            double sq = 0.0;
                            const float sc_gain = dbToLinear(sc.volume_db);
                            for (uint32_t i = 0; i < frame_count; ++i)
                            {
                                const float l = sc.mix_buffer[i].left * sc_gain;
                                const float r = sc.mix_buffer[i].right * sc_gain;
                                sq += 0.5 * (static_cast<double>(l) * l + static_cast<double>(r) * r);
                            }
                            sc_rms = static_cast<float>(std::sqrt(sq / static_cast<double>(frame_count)));
                        }
                        const float sc_db = linearToDb(sc_rms);
                        if (sc_db > b.ducking.threshold_db)
                        {
                            const float knee = Math::clampf((sc_db - b.ducking.threshold_db) / 6.0f, 0.25f, 1.0f);
                            target_duck_db = b.ducking.amount_db * knee;
                        }
                    }
                    const float tau = (target_duck_db < b.duck_env_db)
                                          ? std::max(0.001f, b.ducking.attack_ms * 0.001f)
                                          : std::max(0.005f, b.ducking.release_ms * 0.001f);
                    const float coeff = 1.0f - std::exp(-block_dt / tau);
                    b.duck_env_db += (target_duck_db - b.duck_env_db) * coeff;
                    if (std::abs(b.duck_env_db) < 0.02f && target_duck_db == 0.0f) b.duck_env_db = 0.0f;
                }
                else
                {
                    b.duck_env_db = 0.0f;
                }

                const float bus_gain = dbToLinear(b.volume_db + b.duck_env_db);
                float peak_l = 0.0f, peak_r = 0.0f;
                double sum_sq_l = 0.0, sum_sq_r = 0.0;

                for (uint32_t i = 0; i < frame_count; ++i)
                {
                    const float sl = sanitizeSample(buf[i].left * bus_gain);
                    const float sr = sanitizeSample(buf[i].right * bus_gain);
                    buf[i] = {sl, sr};
                    peak_l = std::max(peak_l, std::abs(sl));
                    peak_r = std::max(peak_r, std::abs(sr));
                    sum_sq_l += static_cast<double>(sl) * sl;
                    sum_sq_r += static_cast<double>(sr) * sr;
                }

                b.peak_l_lin = std::max(peak_l, b.peak_l_lin * 0.85f);
                b.peak_r_lin = std::max(peak_r, b.peak_r_lin * 0.85f);
                b.rms_l_lin = static_cast<float>(std::sqrt(sum_sq_l / static_cast<double>(frame_count)));
                b.rms_r_lin = static_cast<float>(std::sqrt(sum_sq_r / static_cast<double>(frame_count)));

                b.analyzer.pushFrames(buf.data(), frame_count, sample_rate_);
                bus_processed[idx] = true;

                // Cascade into downstream Send bus (always processed AFTER `idx` in topo_order!)
                if (idx > 0)
                {
                    const int dst = send_idx[idx];
                    if (dst >= 0 && dst < static_cast<int>(bus_count))
                    {
                        auto &dst_buf = buses_[static_cast<size_t>(dst)].mix_buffer;
                        for (uint32_t i = 0; i < frame_count; ++i)
                        {
                            dst_buf[i] += buf[i];
                        }
                    }
                }
            }

            //------------------------------------------------------------------
            // Step 4: Output Master bus with hard safety clamp [-1.0, +1.0]
            //------------------------------------------------------------------
            const auto &master_buf = buses_[0].mix_buffer;
            for (uint32_t i = 0; i < frame_count; ++i)
            {
                out_frames[i].left = Math::clampf(sanitizeSample(master_buf[i].left), -1.0f, 1.0f);
                out_frames[i].right = Math::clampf(sanitizeSample(master_buf[i].right), -1.0f, 1.0f);
            }

            total_mixed_frames_ += frame_count;
        }

        void AudioServer::sdlAudioCallback(void *userdata, uint8_t *stream, int len)
        {
            if (!stream || len <= 0) return;
            AudioServer *self = static_cast<AudioServer *>(userdata);
            const uint32_t frames = static_cast<uint32_t>(len) / static_cast<uint32_t>(sizeof(StereoFrame));
            if (!self || frames == 0)
            {
                std::memset(stream, 0, static_cast<size_t>(len));
                return;
            }

            std::lock_guard<std::mutex> lock(self->mutex_);
            if (self->deterministic_)
            {
                std::memset(stream, 0, static_cast<size_t>(len));
                return;
            }
            ++self->callback_count_;
            self->mixBlockLocked(reinterpret_cast<StereoFrame *>(stream), frames);
        }

        void AudioServer::stepDeterministic(double dt_seconds, std::vector<StereoFrame> *captured_out)
        {
            if (dt_seconds <= 0.0) return;
            std::lock_guard<std::mutex> lock(mutex_);
            if (!deterministic_) return;

            if (suspendedLocked() && !captured_out) return;
            deterministic_frame_accum_ += dt_seconds * static_cast<double>(sample_rate_);
            const uint32_t total_frames = static_cast<uint32_t>(std::floor(deterministic_frame_accum_));
            deterministic_frame_accum_ -= static_cast<double>(total_frames);
            if (total_frames == 0) return;

            if (captured_out) captured_out->resize(total_frames);
            std::vector<StereoFrame> temp;
            StereoFrame *dst = captured_out ? captured_out->data() : nullptr;

            uint32_t remaining = total_frames;
            uint32_t offset = 0;
            while (remaining > 0)
            {
                const uint32_t chunk = std::min<uint32_t>(remaining, buffer_frames_);
                if (dst)
                {
                    mixBlockLocked(dst + offset, chunk);
                }
                else
                {
                    temp.resize(chunk);
                    mixBlockLocked(temp.data(), chunk);
                }
                offset += chunk;
                remaining -= chunk;
            }
        }

        void AudioServer::stepPreviewMeters(double dt_seconds)
        {
            if (dt_seconds <= 0.0) return;
            std::lock_guard<std::mutex> lock(mutex_);
            if (suspended_ || !simulation_suspended_ || preview_monitor_) return;

            preview_frame_accum_ += std::min(dt_seconds, 0.05) * static_cast<double>(sample_rate_);
            const uint32_t total_frames = static_cast<uint32_t>(std::floor(preview_frame_accum_));
            preview_frame_accum_ -= static_cast<double>(total_frames);
            if (total_frames == 0) return;

            std::vector<StereoFrame> scratch;
            uint32_t remaining = total_frames;
            while (remaining > 0)
            {
                const uint32_t chunk = std::min<uint32_t>(remaining, buffer_frames_);
                scratch.resize(chunk);
                mixBlockLocked(scratch.data(), chunk, /*ignore_simulation_suspend=*/true);
                remaining -= chunk;
            }
        }

        void AudioServer::mixFrames(StereoFrame *out_frames, uint32_t frame_count)
        {
            if (!out_frames || frame_count == 0) return;
            std::lock_guard<std::mutex> lock(mutex_);
            uint32_t remaining = frame_count;
            uint32_t offset = 0;
            while (remaining > 0)
            {
                const uint32_t chunk = std::min<uint32_t>(remaining, std::max<uint32_t>(64u, buffer_frames_));
                mixBlockLocked(out_frames + offset, chunk);
                offset += chunk;
                remaining -= chunk;
            }
        }

        std::vector<StereoFrame> AudioServer::mixFramesToVector(uint32_t frame_count)
        {
            std::vector<StereoFrame> out(frame_count);
            if (frame_count > 0) mixFrames(out.data(), frame_count);
            return out;
        }

        uint64_t AudioServer::totalMixedFrames() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            return total_mixed_frames_;
        }

        uint64_t AudioServer::callbackCount() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            return callback_count_;
        }

    } // namespace Audio
} // namespace Genesis
