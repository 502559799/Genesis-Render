/* Genesis Render - backend-neutral animation playback runtime. */
#ifndef __GENESIS_ANIMATION_PLAYER_HPP__
#define __GENESIS_ANIMATION_PLAYER_HPP__

#include "animation/animation.hpp"

#include <deque>
#include <functional>

namespace Genesis
{
    namespace Animation
    {
        struct RootMotionSettings
        {
            // Selects the Position/Rotation tracks targeting this node.
            int32_t node_index = -1;
            bool enabled = false;
            bool extract_position = true;
            bool extract_rotation = true;
        };

        struct RootMotionDelta
        {
            Math::Vec3 position = Math::Vec3(0.0f);
            Math::Quat rotation = Math::Quat::identity();
        };

        struct AnimationPlayerCallbacks
        {
            std::function<void(const std::string &clip)> started;
            std::function<void(const std::string &clip)> finished;
            std::function<void(const std::string &previous, const std::string &current)> changed;
            std::function<void(const AnimationEvent &event)> custom_event;
        };

        struct AnimationFadeInfo
        {
            std::string clip;
            float weight = 0.0f;
        };

        class AnimationPlayer
        {
        public:
            AnimationPlayer() = default;
            explicit AnimationPlayer(const AnimationLibrary *library) : library_(library) {}

            // The library is non-owning; Playback retains shared clips, so removing
            // a library entry does not invalidate an already playing clip.
            void setLibrary(const AnimationLibrary *library) { library_ = library; }
            const AnimationLibrary *library() const { return library_; }

            // start_time < 0 selects 0 for positive speed and duration for negative
            // speed. play replaces the current clip; crossFade retains all outgoing
            // sources and normalizes their weights with the rest pose.
            bool play(const std::string &clip_name, float start_time = -1.0f);
            bool playBackwards(const std::string &clip_name);
            bool crossFade(const std::string &clip_name, float duration, float start_time = -1.0f);
            void pause(bool paused = true);
            void resume() { pause(false); }
            void stop();
            void seek(float time, bool normalized = false);
            void setSpeed(float speed) { speed_ = std::isfinite(speed) ? speed : 0.0f; }
            float speed() const { return speed_; }

            // Queued clips start when a non-looping current clip finishes. A clip
            // queued from the finished callback is honored in the same advance.
            bool queue(const std::string &clip_name);
            void clearQueue() { queue_.clear(); }
            size_t queuedCount() const { return queue_.size(); }

            // advance updates all outgoing fades and returns an evaluated pose.
            // Nested advance from a callback is ignored to protect runtime state.
            AnimationPose advance(float delta_seconds, bool sample_pose = true);
            bool canHoldPose() const;
            AnimationPose evaluate() const;
            AnimationPose sample(const std::string &clip_name, float time) const;

            bool isPlaying() const;
            bool isPaused() const { return paused_; }
            bool isFinished() const { return finished_; }
            std::string currentClip() const;
            float currentTime() const;
            float currentWeight() const { return current_.weight; }
            std::vector<AnimationFadeInfo> activeFades() const;

            void setRestPose(const AnimationPose &pose) { rest_pose_ = pose; }
            const AnimationPose &restPose() const { return rest_pose_; }
            void setCallbacks(const AnimationPlayerCallbacks &callbacks) { callbacks_ = callbacks; }
            const AnimationPlayerCallbacks &callbacks() const { return callbacks_; }

            void setRootMotion(const RootMotionSettings &settings) { root_settings_ = settings; }
            const RootMotionSettings &rootMotionSettings() const { return root_settings_; }
            // Delta belongs to the most recent advance and includes loop seams.
            const RootMotionDelta &rootMotionDelta() const { return root_delta_; }
            RootMotionDelta consumeRootMotion();

            // Monotonically increases when playback control changes. Editors can
            // use it to detect callback-driven reentrant state changes.
            uint64_t generation() const { return generation_; }

        private:
            struct Playback
            {
                AnimationLibrary::ConstClipPtr clip;
                float time = 0.0f;
                float weight = 1.0f;
                float fade_start_weight = 1.0f;
                bool finished_notified = false;
            };

            bool activate(const std::string &clip_name, float start_time, float fade_duration);
            void notifyStart(const std::string &previous);
            void advancePlayback(Playback &playback, float delta) const;
            void extractRootMotion(const AnimationClip &clip, float from, float to);
            uint64_t beginControlChange() { return ++generation_; }

            const AnimationLibrary *library_ = nullptr;
            Playback current_;
            std::vector<Playback> outgoing_;
            std::deque<std::string> queue_;
            AnimationPose rest_pose_;
            AnimationPlayerCallbacks callbacks_;
            RootMotionSettings root_settings_;
            RootMotionDelta root_delta_;
            std::vector<AnimationEvent> pending_events_;
            float speed_ = 1.0f;
            float fade_duration_ = 0.0f;
            float fade_elapsed_ = 0.0f;
            bool paused_ = false;
            bool finished_ = false;
            bool in_advance_ = false;
            uint64_t generation_ = 0;
        };
    } // namespace Animation
} // namespace Genesis

#endif /* __GENESIS_ANIMATION_PLAYER_HPP__ */
