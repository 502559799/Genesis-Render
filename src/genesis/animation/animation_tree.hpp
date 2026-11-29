/* Genesis Render - composable animation nodes and state machines. */
#ifndef __GENESIS_ANIMATION_TREE_HPP__
#define __GENESIS_ANIMATION_TREE_HPP__

#include "animation/animation.hpp"

#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Genesis
{
    namespace Animation
    {
        class AnimationTree;

        class AnimationNode
        {
        public:
            virtual ~AnimationNode() = default;
            virtual AnimationPose evaluate(AnimationTree &tree, float dt) = 0;
            virtual bool validate(std::string *error) const = 0;
        };

        class ClipNode : public AnimationNode
        {
        public:
            std::string clip;
            float time = 0.0f;
            float speed = 1.0f;
            AnimationPose evaluate(AnimationTree &tree, float dt) override;
            bool validate(std::string *error) const override;
        };

        class Blend2Node : public AnimationNode
        {
        public:
            std::shared_ptr<AnimationNode> a, b;
            float weight = 0.5f;
            AnimationPose evaluate(AnimationTree &tree, float dt) override;
            bool validate(std::string *error) const override;
        };

        class Add2Node : public AnimationNode
        {
        public:
            std::shared_ptr<AnimationNode> base, additive, reference;
            float weight = 1.0f;
            AnimationPose evaluate(AnimationTree &tree, float dt) override;
            bool validate(std::string *error) const override;
        };

        // 1D parameter-driven blend space (e.g. Idle@0 -> Walk@0.5 -> Run@1.0).
        // Reads `parameter` from AnimationTree parameters when non-empty and present,
        // otherwise falls back to `position`.
        class BlendSpace1DNode : public AnimationNode
        {
        public:
            struct Point
            {
                float pos = 0.0f;
                std::shared_ptr<AnimationNode> node;
            };

            std::string parameter;
            float position = 0.0f;
            std::vector<Point> points;

            void addPoint(float pos, std::shared_ptr<AnimationNode> node);
            AnimationPose evaluate(AnimationTree &tree, float dt) override;
            bool validate(std::string *error) const override;
        };

        enum class TransitionMode : uint8_t { Immediate, Sync, AtEnd };
        enum class AdvanceMode : uint8_t { Disabled, Enabled, Auto };

        struct AnimationTransition
        {
            std::string from, to;
            TransitionMode mode = TransitionMode::Immediate;
            AdvanceMode advance_mode = AdvanceMode::Auto;
            float duration = 0.2f;
            int32_t priority = 1;
            bool reset = true;
            std::string condition;
        };

        struct AnimationState
        {
            std::string name;
            std::string clip;
            float speed = 1.0f;
        };

        class AnimationStateMachine
        {
        public:
            std::vector<AnimationState> states;
            std::vector<AnimationTransition> transitions;

            bool start(const std::string &state, const AnimationLibrary &library);
            bool travel(const std::string &target);
            void setCondition(const std::string &name, bool value) { conditions_[name] = value; }
            void setFloat(const std::string &name, float value) { floats_[name] = value; }
            float getFloat(const std::string &name, float fallback = 0.0f) const
            {
                auto it = floats_.find(name);
                return it != floats_.end() ? it->second : fallback;
            }
            void trigger(const std::string &name) { triggers_.insert(name); }
            void clearTrigger(const std::string &name) { triggers_.erase(name); }
            AnimationPose evaluate(const AnimationLibrary &library, float dt);
            bool validate(std::string *error) const;

            const std::string &currentState() const { return current_; }
            const std::string &previousState() const { return previous_; }
            float stateTime() const { return state_time_; }
            float transitionWeight() const;
            bool transitioning() const { return !previous_.empty(); }
            bool hasTravelRequest() const { return !route_.empty(); }

        private:
            const AnimationState *findState(const std::string &name) const;
            bool conditionPassed(const AnimationTransition &transition);
            bool beginTransition(const std::string &target, const AnimationTransition &transition, const AnimationLibrary &library);

            std::unordered_map<std::string, bool> conditions_;
            std::unordered_map<std::string, float> floats_;
            std::unordered_set<std::string> triggers_;
            std::vector<std::string> route_;
            std::string current_, previous_;
            float state_time_ = 0.0f, previous_time_ = 0.0f;
            float fade_time_ = 0.0f, fade_duration_ = 0.0f;
        };

        class StateMachineNode : public AnimationNode
        {
        public:
            AnimationStateMachine machine;
            AnimationPose evaluate(AnimationTree &tree, float dt) override;
            bool validate(std::string *error) const override;
        };

        class AnimationTree
        {
        public:
            std::shared_ptr<AnimationNode> root;
            bool active = true;

            void setLibrary(const AnimationLibrary *library) { library_ = library; }
            const AnimationLibrary *library() const { return library_; }
            void setParameter(const std::string &name, float value) { parameters_[name] = value; }
            float getParameter(const std::string &name, float fallback = 0.0f) const
            {
                auto it = parameters_.find(name);
                return it != parameters_.end() ? it->second : fallback;
            }
            bool hasParameter(const std::string &name) const { return parameters_.count(name) != 0; }
            const std::unordered_map<std::string, float> &parameters() const { return parameters_; }
            AnimationPose advance(float dt);
            bool validate(std::string *error) const;

        private:
            const AnimationLibrary *library_ = nullptr;
            std::unordered_map<std::string, float> parameters_;
            bool evaluating_ = false; // rejects accidental recursive evaluation
        };
    } // namespace Animation
} // namespace Genesis

#endif
