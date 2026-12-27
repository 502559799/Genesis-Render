/*
 * Genesis Render - backend-neutral animation data, sampling and pose blending.
 *
 * This header intentionally has no ECS or renderer dependencies. node_index is
 * an application-defined skeleton/node index; -1 addresses the animated entity.
 */
#ifndef __GENESIS_ANIMATION_HPP__
#define __GENESIS_ANIMATION_HPP__

#include "foundation_layer/math/math.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace Genesis
{
    namespace Animation
    {
        using AnimationValue = std::variant<bool, int32_t, float, Math::Vec2, Math::Vec3,
                                            Math::Vec4, Math::Quat, Math::Color, std::string>;

        enum class Interpolation : uint8_t
        {
            Nearest,
            Linear,
            Cubic
        };

        enum class LoopMode : uint8_t
        {
            None,
            Repeat,
            PingPong
        };

        enum class Channel : uint8_t
        {
            Position,
            Rotation,
            Scale,
            Value,
            Method,
            MorphWeights
        };

        // Cubic tangents are per-second Hermite slopes. A tangent whose type
        // differs from the key value is treated as zero. Thus the default
        // float(0) tangent is convenient for every value type.
        struct Keyframe
        {
            float time = 0.0f;
            AnimationValue value = 0.0f;
            AnimationValue in_tangent = 0.0f;
            AnimationValue out_tangent = 0.0f;
        };

        struct AnimationEvent
        {
            float time = 0.0f;
            std::string name;
            AnimationValue value = 0.0f;
            int32_t node_index = -1;
        };

        struct AnimationTrack
        {
            int32_t node_index = -1;
            Channel channel = Channel::Value;
            std::string property;
            Interpolation interpolation = Interpolation::Linear;
            std::vector<Keyframe> keys;
            // Parallel per-key morph target weight vectors for Channel::MorphWeights.
            std::vector<std::vector<float>> morph_values;
            std::vector<std::vector<float>> morph_in_tangents;
            std::vector<std::vector<float>> morph_out_tangents;

            // addKey replaces a key at the same time; all editing keeps order.
            void addKey(const Keyframe &key);
            bool removeKey(float time, float tolerance = 1e-5f);
            void sortKeys();
            // Computes smooth Catmull-Rom Hermite tangents for numeric/vector keys
            // and switches interpolation to Cubic.
            void computeAutoTangents();
            bool validate(std::string *error = nullptr) const;

            // Returns false for an empty track. Sampling clamps to end keys.
            bool sample(float time, AnimationValue &out_value) const;
            bool sampleMorphWeights(float time, std::vector<float> &out_weights) const;
        };

        struct NodePose
        {
            enum Mask : uint8_t
            {
                PositionMask = 1u,
                RotationMask = 2u,
                ScaleMask = 4u,
                MorphMask = 8u
            };

            Math::Vec3 position = Math::Vec3(0.0f);
            Math::Quat rotation = Math::Quat::identity();
            Math::Vec3 scale = Math::Vec3(1.0f);
            std::vector<float> morph_weights;
            uint8_t mask = 0;
        };

        struct PropertyPose
        {
            int32_t node_index = -1;
            std::string property;
            AnimationValue value = 0.0f;
        };

        struct AnimationPose
        {
            std::unordered_map<int32_t, NodePose> nodes;
            std::vector<PropertyPose> properties;
            std::vector<AnimationEvent> events;

            void clear();
            void setProperty(int32_t node_index, const std::string &property, const AnimationValue &value);
            const AnimationValue *findProperty(int32_t node_index, const std::string &property) const;
        };

        struct AnimationClip
        {
            std::string name;
            float duration = 0.0f;
            LoopMode loop_mode = LoopMode::None;
            std::vector<AnimationTrack> tracks;
            std::vector<AnimationEvent> events;

            bool validate(std::string *error = nullptr) const;
            void sort();

            // Maps an unwrapped timeline position to clip-local sample time.
            // Repeat maps exact positive seams to zero. PingPong uses a 2D period.
            float resolveTime(float time) const;
            float sampleClippedTime(float time) const;

            // Samples continuous tracks. When include_events is true, clip and
            // Method events exactly at the resolved time are also put in the pose.
            AnimationPose sample(float time, bool include_events = true) const;
            AnimationPose sampleNormalized(float normalized_time, bool include_events = true) const;
            AnimationPose sampleClipped(float time, bool include_events = true) const;

            // Emits clip and Method events crossed on the unwrapped timeline,
            // including reverse playback and any number of loop crossings.
            // The origin is excluded and the destination included, except that
            // a loop seam emits a key at the newly entered cycle's first time.
            void collectEvents(float from_time, float to_time,
                               std::vector<AnimationEvent> &out_events) const;
        };

        // Basic value interpolation is public so tools can preview individual
        // tracks without constructing a clip. Cubic uses supplied Hermite slopes.
        AnimationValue interpolateValue(const AnimationValue &a, const AnimationValue &b,
                                        float t, Interpolation interpolation = Interpolation::Linear,
                                        const AnimationValue &out_tangent = AnimationValue(0.0f),
                                        const AnimationValue &in_tangent = AnimationValue(0.0f));

        struct WeightedPose
        {
            const AnimationPose *pose = nullptr;
            float weight = 0.0f;
        };

        // Blends arbitrary pose counts. Weights above one are normalized; a
        // residual below one is filled from rest_pose. Missing channels also
        // fall back to rest per channel, not merely for the whole pose.
        AnimationPose blendWeightedPoses(const std::vector<WeightedPose> &poses,
                                         const AnimationPose &rest_pose = AnimationPose());
        AnimationPose blendPoses(const AnimationPose &a, const AnimationPose &b, float t);

        // Add2 semantics: base + (animated - reference) * weight. Rotation uses
        // a shortest-path relative quaternion; scale uses component difference.
        AnimationPose additiveBlend(const AnimationPose &base, const AnimationPose &animated,
                                    const AnimationPose &reference, float weight = 1.0f);

        class AnimationLibrary
        {
        public:
            using ClipPtr = std::shared_ptr<AnimationClip>;
            using ConstClipPtr = std::shared_ptr<const AnimationClip>;

            // add validates the clip and rejects empty/duplicate names.
            bool add(const ClipPtr &clip, std::string *error = nullptr);
            ClipPtr create(const std::string &name, std::string *error = nullptr);
            ConstClipPtr find(const std::string &name) const;
            ClipPtr findMutable(const std::string &name);
            bool remove(const std::string &name);
            void clear() { clips_.clear(); }
            size_t size() const { return clips_.size(); }
            bool contains(const std::string &name) const;
            std::vector<std::string> names() const;

        private:
            std::unordered_map<std::string, ClipPtr> clips_;
        };
    } // namespace Animation
} // namespace Genesis

#endif /* __GENESIS_ANIMATION_HPP__ */
