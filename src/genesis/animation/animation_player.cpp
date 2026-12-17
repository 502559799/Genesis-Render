#include "animation/animation_player.hpp"

#include <algorithm>
#include <cmath>

namespace Genesis
{
    namespace Animation
    {
        namespace
        {
            struct RootSample
            {
                Math::Vec3 position = Math::Vec3(0.0f);
                Math::Quat rotation = Math::Quat::identity();
            };

            RootSample sampleRoot(const AnimationClip &clip, int32_t node, float time, bool repeat_end = false)
            {
                RootSample result;
                const float local = repeat_end ? clip.duration : clip.resolveTime(time);
                for (const AnimationTrack &track : clip.tracks)
                {
                    if (track.node_index != node) continue;
                    AnimationValue value;
                    if (!track.sample(local, value)) continue;
                    if (track.channel == Channel::Position && std::holds_alternative<Math::Vec3>(value)) result.position = std::get<Math::Vec3>(value);
                    else if (track.channel == Channel::Rotation && std::holds_alternative<Math::Quat>(value)) result.rotation = std::get<Math::Quat>(value).normalized();
                }
                return result;
            }
        }

        bool AnimationPlayer::play(const std::string &clip_name, float start_time)
        {
            return activate(clip_name, start_time, 0.0f);
        }

        bool AnimationPlayer::playBackwards(const std::string &clip_name)
        {
            setSpeed(-std::fabs(speed_ ? speed_ : 1.0f));
            return activate(clip_name, -1.0f, 0.0f);
        }

        bool AnimationPlayer::crossFade(const std::string &clip_name, float duration, float start_time)
        {
            return activate(clip_name, start_time, std::max(0.0f, duration));
        }

        bool AnimationPlayer::activate(const std::string &clip_name, float start_time, float fade_duration)
        {
            if (!library_) return false;
            AnimationLibrary::ConstClipPtr clip = library_->find(clip_name);
            if (!clip) return false;
            const std::string previous = currentClip();
            beginControlChange();
            if (fade_duration > 0.0f && current_.clip)
            {
                current_.fade_start_weight = current_.weight;
                outgoing_.push_back(current_);
                fade_duration_ = fade_duration;
                fade_elapsed_ = 0.0f;
                current_.weight = 0.0f;
            }
            else
            {
                outgoing_.clear();
                fade_duration_ = fade_elapsed_ = 0.0f;
                current_.weight = 1.0f;
            }
            current_.clip = clip;
            current_.time = start_time < 0.0f ? (speed_ < 0.0f ? clip->duration : 0.0f)
                                               : Math::clampf(start_time, 0.0f, clip->duration);
            current_.finished_notified = false;
            current_.fade_start_weight = current_.weight;
            paused_ = false;
            finished_ = false;
            pending_events_.clear();
            root_delta_ = RootMotionDelta{};
            notifyStart(previous);
            return true;
        }

        void AnimationPlayer::notifyStart(const std::string &previous)
        {
            const std::string current = currentClip();
            if (callbacks_.started) callbacks_.started(current);
            if (callbacks_.changed && previous != current) callbacks_.changed(previous, current);
        }

        void AnimationPlayer::pause(bool paused)
        {
            paused_ = paused;
        }

        void AnimationPlayer::stop()
        {
            beginControlChange();
            current_ = Playback{};
            outgoing_.clear();
            queue_.clear();
            pending_events_.clear();
            root_delta_ = RootMotionDelta{};
            fade_duration_ = fade_elapsed_ = 0.0f;
            paused_ = false;
            finished_ = false;
        }

        void AnimationPlayer::seek(float time, bool normalized)
        {
            if (!current_.clip) return;
            beginControlChange();
            const float target = normalized ? time * current_.clip->duration : time;
            current_.time = Math::clampf(target, 0.0f, current_.clip->duration);
            current_.finished_notified = false;
            finished_ = false;
            pending_events_.clear();
        }

        bool AnimationPlayer::queue(const std::string &clip_name)
        {
            if (!library_ || !library_->find(clip_name)) return false;
            if (!current_.clip) return play(clip_name);
            queue_.push_back(clip_name);
            return true;
        }

        void AnimationPlayer::advancePlayback(Playback &playback, float delta) const
        {
            if (!playback.clip) return;
            playback.time += delta;
            if (playback.clip->loop_mode != LoopMode::None) return;
            const bool end = delta >= 0.0f ? playback.time >= playback.clip->duration : playback.time <= 0.0f;
            if (end)
            {
                playback.time = delta >= 0.0f ? playback.clip->duration : 0.0f;
                playback.finished_notified = true;
            }
        }

        void AnimationPlayer::extractRootMotion(const AnimationClip &clip, float from, float to)
        {
            if (!root_settings_.enabled || from == to) return;
            const bool forward = to > from;
            const float step = forward ? 1.0f : -1.0f;
            float cursor = from;
            uint32_t iterations = 0;
            auto accumulate = [&](float a, float b, bool repeat_end, bool repeat_start = false)
            {
                const RootSample start = sampleRoot(clip, root_settings_.node_index, a, repeat_start);
                const RootSample end = sampleRoot(clip, root_settings_.node_index, b, repeat_end);
                if (root_settings_.extract_position) root_delta_.position += end.position - start.position;
                if (root_settings_.extract_rotation)
                    root_delta_.rotation = ((end.rotation * start.rotation.inverse()) * root_delta_.rotation).normalized();
            };
            while ((forward ? cursor < to : cursor > to) && iterations++ < 2048)
            {
                float next = to;
                bool seam = false;
                if (clip.loop_mode != LoopMode::None && clip.duration > 1e-7f)
                {
                    float boundary = (std::floor(cursor / clip.duration) + (forward ? 1.0f : 0.0f)) * clip.duration;
                    if (!forward && std::fabs(boundary - cursor) < 1e-7f) boundary -= clip.duration;
                    if ((forward && boundary <= next) || (!forward && boundary >= next))
                    {
                        next = boundary;
                        seam = true;
                    }
                }
                const bool clamped = forward ? next > to : next < to;
                if (clamped) next = to;
                // Repeat's exact positive seam resolves to zero.  The outgoing
                // segment must nevertheless sample the previous cycle's end.
                const bool repeat_end = seam && clip.loop_mode == LoopMode::Repeat && forward;
                const bool repeat_start = seam && clip.loop_mode == LoopMode::Repeat && !forward &&
                    std::fabs(cursor / clip.duration - std::round(cursor / clip.duration)) < 1e-5f;
                accumulate(cursor, next, repeat_end, repeat_start);
                cursor = next;
                if (seam && cursor == to) break;
                if (seam && iterations >= 2047) break;
                if (clip.loop_mode == LoopMode::None) break;
            }
        }

        bool AnimationPlayer::canHoldPose() const
        {
            if (!isPlaying() || !outgoing_.empty() || root_settings_.enabled) return false;
            for (const auto &track : current_.clip->tracks)
                if (track.node_index < 0 || track.channel == Channel::Value || track.channel == Channel::Method)
                    return false;
            return true;
        }

        AnimationPose AnimationPlayer::advance(float delta_seconds, bool sample_pose)
        {
            if (in_advance_) return evaluate();
            in_advance_ = true;
            root_delta_ = RootMotionDelta{};
            pending_events_.clear();
            if (paused_ || !current_.clip || !std::isfinite(delta_seconds))
            {
                in_advance_ = false;
                return evaluate();
            }
            const uint64_t token = generation_;
            const float dt = delta_seconds * speed_;
            AnimationLibrary::ConstClipPtr advanced_clip = current_.clip;
            const float from = current_.time;
            if (!finished_)
            {
                advancePlayback(current_, dt);
                extractRootMotion(*advanced_clip, from, current_.time);
                advanced_clip->collectEvents(from, current_.time, pending_events_);
            }
            for (Playback &outgoing : outgoing_) advancePlayback(outgoing, dt);

            if (fade_duration_ > 0.0f)
            {
                fade_elapsed_ += delta_seconds;
                const float t = Math::saturate(fade_elapsed_ / fade_duration_);
                current_.weight = t;
                for (Playback &outgoing : outgoing_) outgoing.weight = outgoing.fade_start_weight * (1.0f - t);
                if (t >= 1.0f)
                {
                    outgoing_.clear();
                    fade_duration_ = fade_elapsed_ = 0.0f;
                }
            }
            outgoing_.erase(std::remove_if(outgoing_.begin(), outgoing_.end(), [](const Playback &p) { return p.weight <= 1e-6f; }), outgoing_.end());

            for (const AnimationEvent &event : pending_events_)
            {
                if (generation_ != token) break;
                if (callbacks_.custom_event) callbacks_.custom_event(event);
            }
            if (generation_ == token && current_.clip && current_.finished_notified && !finished_)
            {
                finished_ = true;
                const std::string finished_name = currentClip();
                if (callbacks_.finished) callbacks_.finished(finished_name);
                if (generation_ == token && !queue_.empty())
                {
                    const std::string next = queue_.front();
                    queue_.pop_front();
                    activate(next, -1.0f, 0.0f);
                }
            }
            in_advance_ = false;
            if (!sample_pose && token == generation_ && !finished_)
            {
                AnimationPose held;
                held.events = pending_events_;
                return held;
            }
            return evaluate();
        }

        AnimationPose AnimationPlayer::evaluate() const
        {
            std::vector<WeightedPose> poses;
            if (current_.clip)
            {
                AnimationPose current_sample = current_.clip->sample(current_.time, false);
                std::vector<AnimationPose> outgoing_samples;
                outgoing_samples.reserve(outgoing_.size());
                poses.push_back({&current_sample, current_.weight});
                for (const Playback &outgoing : outgoing_)
                {
                    if (!outgoing.clip) continue;
                    outgoing_samples.emplace_back(outgoing.clip->sample(outgoing.time, false));
                    poses.push_back({&outgoing_samples.back(), outgoing.weight});
                }
                AnimationPose result = blendWeightedPoses(poses, rest_pose_);
                result.events = pending_events_;
                return result;
            }
            AnimationPose result = rest_pose_;
            result.events = pending_events_;
            return result;
        }

        AnimationPose AnimationPlayer::sample(const std::string &clip_name, float time) const
        {
            if (!library_) return AnimationPose();
            auto clip = library_->find(clip_name);
            return clip ? clip->sample(time) : AnimationPose();
        }

        bool AnimationPlayer::isPlaying() const { return current_.clip != nullptr && !paused_ && !finished_; }
        std::string AnimationPlayer::currentClip() const { return current_.clip ? current_.clip->name : std::string(); }
        float AnimationPlayer::currentTime() const { return current_.clip ? current_.clip->resolveTime(current_.time) : 0.0f; }

        std::vector<AnimationFadeInfo> AnimationPlayer::activeFades() const
        {
            std::vector<AnimationFadeInfo> result;
            if (current_.clip) result.push_back({currentClip(), current_.weight});
            for (const Playback &outgoing : outgoing_)
                if (outgoing.clip) result.push_back({outgoing.clip->name, outgoing.weight});
            return result;
        }

        RootMotionDelta AnimationPlayer::consumeRootMotion()
        {
            RootMotionDelta result = root_delta_;
            root_delta_ = RootMotionDelta{};
            return result;
        }
    } // namespace Animation
} // namespace Genesis
