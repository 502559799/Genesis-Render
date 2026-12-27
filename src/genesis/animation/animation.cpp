/* Genesis Render - animation data, sampling and pose blending. */
#include "animation/animation.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <type_traits>

namespace Genesis
{
    namespace Animation
    {
        namespace
        {
            bool fail(std::string *error, const std::string &message)
            {
                if (error) *error = message;
                return false;
            }

            template <typename T>
            T lerpNumber(const T &a, const T &b, float t)
            {
                return a + (b - a) * t;
            }

            template <typename T>
            T hermiteNumber(const T &p0, const T &m0, const T &p1, const T &m1,
                            float t, float dt)
            {
                const float t2 = t * t;
                const float t3 = t2 * t;
                const float h00 = 2.0f * t3 - 3.0f * t2 + 1.0f;
                const float h10 = t3 - 2.0f * t2 + t;
                const float h01 = -2.0f * t3 + 3.0f * t2;
                const float h11 = t3 - t2;
                return p0 * h00 + m0 * (h10 * dt) + p1 * h01 + m1 * (h11 * dt);
            }

            Math::Vec4 asVec4(const Math::Color &c) { return Math::Vec4(c.r, c.g, c.b, c.a); }
            Math::Color asColor(const Math::Vec4 &v) { return Math::Color(v.x, v.y, v.z, v.w); }
            Math::Vec4 asVec4(const Math::Quat &q) { return Math::Vec4(q.x, q.y, q.z, q.w); }
            Math::Quat asQuat(const Math::Vec4 &v) { return Math::Quat(v.x, v.y, v.z, v.w); }
            Math::Quat negate(const Math::Quat &q) { return Math::Quat(-q.x, -q.y, -q.z, -q.w); }
            float dot(const Math::Quat &a, const Math::Quat &b)
            {
                return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
            }

            AnimationValue zeroLike(const AnimationValue &v)
            {
                if (std::holds_alternative<float>(v)) return AnimationValue(0.0f);
                if (std::holds_alternative<Math::Vec2>(v)) return AnimationValue(Math::Vec2(0.0f));
                if (std::holds_alternative<Math::Vec3>(v)) return AnimationValue(Math::Vec3(0.0f));
                if (std::holds_alternative<Math::Vec4>(v)) return AnimationValue(Math::Vec4(0.0f));
                if (std::holds_alternative<Math::Quat>(v)) return AnimationValue(Math::Quat(0, 0, 0, 0));
                if (std::holds_alternative<Math::Color>(v)) return AnimationValue(Math::Color(0, 0, 0, 0));
                if (std::holds_alternative<std::string>(v)) return AnimationValue(std::string());
                if (std::holds_alternative<int32_t>(v)) return AnimationValue(int32_t(0));
                return AnimationValue(false);
            }

            template <typename T>
            AnimationValue cubicNumber(const AnimationValue &a, const AnimationValue &b,
                                       const AnimationValue &out_tangent, const AnimationValue &in_tangent,
                                       float t, float dt)
            {
                const T &p0 = std::get<T>(a);
                const T &p1 = std::get<T>(b);
                const T m0 = std::holds_alternative<T>(out_tangent) ? std::get<T>(out_tangent) : T(0.0f);
                const T m1 = std::holds_alternative<T>(in_tangent) ? std::get<T>(in_tangent) : T(0.0f);
                return AnimationValue(hermiteNumber(p0, m0, p1, m1, t, dt));
            }

            bool finiteValue(const AnimationValue &v)
            {
                if (const float *f = std::get_if<float>(&v)) return std::isfinite(*f);
                if (const Math::Vec2 *x = std::get_if<Math::Vec2>(&v))
                    return std::isfinite(x->x) && std::isfinite(x->y);
                if (const Math::Vec3 *x = std::get_if<Math::Vec3>(&v))
                    return std::isfinite(x->x) && std::isfinite(x->y) && std::isfinite(x->z);
                if (const Math::Vec4 *x = std::get_if<Math::Vec4>(&v))
                    return std::isfinite(x->x) && std::isfinite(x->y) && std::isfinite(x->z) && std::isfinite(x->w);
                if (const Math::Quat *x = std::get_if<Math::Quat>(&v))
                    return std::isfinite(x->x) && std::isfinite(x->y) && std::isfinite(x->z) && std::isfinite(x->w);
                if (const Math::Color *x = std::get_if<Math::Color>(&v))
                    return std::isfinite(x->r) && std::isfinite(x->g) && std::isfinite(x->b) && std::isfinite(x->a);
                return true;
            }

            bool expectedChannelType(Channel channel, const AnimationValue &value)
            {
                switch (channel)
                {
                    case Channel::Position:
                    case Channel::Scale: return std::holds_alternative<Math::Vec3>(value);
                    case Channel::Rotation: return std::holds_alternative<Math::Quat>(value);
                    default: return true;
                }
            }

            bool sameTime(float a, float b, float epsilon = 1e-6f)
            {
                return std::fabs(a - b) <= epsilon;
            }

            struct TimeSegment
            {
                float start = 0.0f;
                float end = 0.0f;
                bool entered_repeat_cycle = false;
            };

            // Splits an unwrapped interval at every loop/turnaround boundary.
            // Keeping this in one place makes event and root-motion traversal agree.
            template <typename Fn>
            void forEachTimeSegment(const AnimationClip &clip, float from, float to, Fn fn)
            {
                if (!std::isfinite(from) || !std::isfinite(to) || sameTime(from, to, 0.0f)) return;
                const float d = clip.duration;
                if (d <= 0.0f)
                {
                    fn(TimeSegment{clip.sampleClippedTime(from), clip.sampleClippedTime(to), false});
                    return;
                }
                if (clip.loop_mode == LoopMode::None)
                {
                    const float a = Math::clampf(from, 0.0f, d);
                    const float b = Math::clampf(to, 0.0f, d);
                    if (!sameTime(a, b, 0.0f)) fn(TimeSegment{a, b, false});
                    return;
                }

                const bool forward = to > from;
                float p = from;
                size_t guard = 0;
                while ((forward ? p < to : p > to) && guard++ < 65536)
                {
                    const float cycle = forward ? std::floor(p / d) + 1.0f : std::ceil(p / d) - 1.0f;
                    const float boundary = cycle * d;
                    const float end = forward ? std::min(to, boundary) : std::max(to, boundary);
                    TimeSegment segment;
                    segment.start = clip.resolveTime(p);
                    segment.end = clip.resolveTime(end);
                    segment.entered_repeat_cycle = guard > 1 && clip.loop_mode == LoopMode::Repeat;
                    if (clip.loop_mode == LoopMode::Repeat)
                    {
                        if (forward && sameTime(end, boundary, 0.0f)) segment.end = d;
                        if (!forward && sameTime(p, boundary, 0.0f)) segment.start = d;
                    }
                    if (!sameTime(segment.start, segment.end, 0.0f) || sameTime(end, boundary, 0.0f))
                        fn(segment);
                    p = end;
                }
                // Pathological huge deltas remain bounded. The final pose is still
                // exact, although intermediate events are intentionally not emitted.
                if (guard >= 65536 && !sameTime(p, to, 0.0f))
                    fn(TimeSegment{clip.resolveTime(p), clip.resolveTime(to), false});
            }

            std::vector<AnimationEvent> eventDefinitions(const AnimationClip &clip)
            {
                std::vector<AnimationEvent> definitions = clip.events;
                for (const AnimationTrack &track : clip.tracks)
                {
                    if (track.channel != Channel::Method) continue;
                    for (const Keyframe &key : track.keys)
                    {
                        AnimationEvent event;
                        event.time = key.time;
                        event.name = track.property;
                        event.value = key.value;
                        event.node_index = track.node_index;
                        definitions.push_back(event);
                    }
                }
                std::stable_sort(definitions.begin(), definitions.end(),
                                 [](const AnimationEvent &a, const AnimationEvent &b) { return a.time < b.time; });
                return definitions;
            }

            void appendEventsAt(const AnimationClip &clip, float time, AnimationPose &pose)
            {
                const std::vector<AnimationEvent> definitions = eventDefinitions(clip);
                for (const AnimationEvent &event : definitions)
                    if (sameTime(event.time, time)) pose.events.push_back(event);
            }

            Math::Vec3 channelVec3(const NodePose &node, Channel channel)
            {
                return channel == Channel::Position ? node.position : node.scale;
            }
            void setChannelVec3(NodePose &node, Channel channel, const Math::Vec3 &value)
            {
                if (channel == Channel::Position) node.position = value;
                else node.scale = value;
            }
            uint8_t channelMask(Channel channel)
            {
                return channel == Channel::Position ? NodePose::PositionMask : NodePose::ScaleMask;
            }

            bool propertyLess(const PropertyPose &p, int32_t node, const std::string &name)
            {
                return p.node_index < node || (p.node_index == node && p.property < name);
            }

            AnimationValue scaleValue(const AnimationValue &value, float scale)
            {
                if (const float *v = std::get_if<float>(&value)) return AnimationValue(*v * scale);
                if (const Math::Vec2 *v = std::get_if<Math::Vec2>(&value)) return AnimationValue(*v * scale);
                if (const Math::Vec3 *v = std::get_if<Math::Vec3>(&value)) return AnimationValue(*v * scale);
                if (const Math::Vec4 *v = std::get_if<Math::Vec4>(&value)) return AnimationValue(*v * scale);
                if (const Math::Quat *v = std::get_if<Math::Quat>(&value))
                    return AnimationValue(Math::Quat(v->x * scale, v->y * scale, v->z * scale, v->w * scale));
                if (const Math::Color *v = std::get_if<Math::Color>(&value))
                    return AnimationValue(Math::Color(v->r * scale, v->g * scale, v->b * scale, v->a * scale));
                return value;
            }

            AnimationValue addValues(const AnimationValue &a, const AnimationValue &b)
            {
                if (a.index() != b.index()) return a;
                if (const float *x = std::get_if<float>(&a)) return AnimationValue(*x + std::get<float>(b));
                if (const Math::Vec2 *x = std::get_if<Math::Vec2>(&a)) return AnimationValue(*x + std::get<Math::Vec2>(b));
                if (const Math::Vec3 *x = std::get_if<Math::Vec3>(&a)) return AnimationValue(*x + std::get<Math::Vec3>(b));
                if (const Math::Vec4 *x = std::get_if<Math::Vec4>(&a)) return AnimationValue(*x + std::get<Math::Vec4>(b));
                if (const Math::Quat *x = std::get_if<Math::Quat>(&a))
                {
                    const Math::Quat &y = std::get<Math::Quat>(b);
                    return AnimationValue(Math::Quat(x->x + y.x, x->y + y.y, x->z + y.z, x->w + y.w));
                }
                if (const Math::Color *x = std::get_if<Math::Color>(&a))
                {
                    const Math::Color &y = std::get<Math::Color>(b);
                    return AnimationValue(Math::Color(x->r + y.r, x->g + y.g, x->b + y.b, x->a + y.a));
                }
                return a;
            }

            bool additiveValue(const AnimationValue &v)
            {
                return std::holds_alternative<float>(v) || std::holds_alternative<Math::Vec2>(v) ||
                       std::holds_alternative<Math::Vec3>(v) || std::holds_alternative<Math::Vec4>(v) ||
                       std::holds_alternative<Math::Quat>(v) || std::holds_alternative<Math::Color>(v);
            }
        } // namespace

        void AnimationTrack::addKey(const Keyframe &key)
        {
            auto it = std::lower_bound(keys.begin(), keys.end(), key.time,
                                       [](const Keyframe &k, float t) { return k.time < t; });
            if (it != keys.end() && sameTime(it->time, key.time, 0.0f)) *it = key;
            else keys.insert(it, key);
        }

        bool AnimationTrack::removeKey(float time, float tolerance)
        {
            auto it = std::lower_bound(keys.begin(), keys.end(), time - tolerance,
                                       [](const Keyframe &k, float t) { return k.time < t; });
            if (it == keys.end() || std::fabs(it->time - time) > tolerance) return false;
            keys.erase(it);
            return true;
        }

        void AnimationTrack::sortKeys()
        {
            if (channel == Channel::MorphWeights && morph_values.size() == keys.size())
            {
                std::vector<size_t> order(keys.size());
                for (size_t i = 0; i < order.size(); ++i) order[i] = i;
                std::stable_sort(order.begin(), order.end(),
                                 [&](size_t a, size_t b) { return keys[a].time < keys[b].time; });
                std::vector<Keyframe> nk;
                std::vector<std::vector<float>> nv, ni, no;
                nk.reserve(keys.size());
                nv.reserve(morph_values.size());
                const bool has_t = morph_in_tangents.size() == keys.size() && morph_out_tangents.size() == keys.size();
                if (has_t) { ni.reserve(keys.size()); no.reserve(keys.size()); }
                for (size_t idx : order)
                {
                    nk.push_back(keys[idx]);
                    nv.push_back(std::move(morph_values[idx]));
                    if (has_t)
                    {
                        ni.push_back(std::move(morph_in_tangents[idx]));
                        no.push_back(std::move(morph_out_tangents[idx]));
                    }
                }
                keys = std::move(nk);
                morph_values = std::move(nv);
                if (has_t) { morph_in_tangents = std::move(ni); morph_out_tangents = std::move(no); }
                return;
            }
            std::stable_sort(keys.begin(), keys.end(), [](const Keyframe &a, const Keyframe &b) { return a.time < b.time; });
        }

        void AnimationTrack::computeAutoTangents()
        {
            sortKeys();
            if (keys.empty()) return;
            auto computeFor = [&](auto tag) -> bool
            {
                using T = decltype(tag);
                if (!std::holds_alternative<T>(keys.front().value)) return false;
                for (const auto &k : keys)
                    if (!std::holds_alternative<T>(k.value)) return false;
                if (keys.size() == 1)
                {
                    keys[0].in_tangent = T(0.0f);
                    keys[0].out_tangent = T(0.0f);
                }
                else
                {
                    for (size_t i = 0; i < keys.size(); ++i)
                    {
                        const size_t i0 = (i == 0) ? 0 : i - 1;
                        const size_t i1 = (i + 1 >= keys.size()) ? keys.size() - 1 : i + 1;
                        const float dt = keys[i1].time - keys[i0].time;
                        const T slope = (dt > 1e-6f)
                            ? (std::get<T>(keys[i1].value) - std::get<T>(keys[i0].value)) * (1.0f / dt)
                            : T(0.0f);
                        keys[i].in_tangent = slope;
                        keys[i].out_tangent = slope;
                    }
                }
                interpolation = Interpolation::Cubic;
                return true;
            };
            if (computeFor(float(0.0f))) return;
            if (computeFor(Math::Vec2(0.0f))) return;
            if (computeFor(Math::Vec3(0.0f))) return;
            (void)computeFor(Math::Vec4(0.0f));
        }

        bool AnimationTrack::validate(std::string *error) const
        {
            if ((channel == Channel::Value || channel == Channel::Method) && property.empty())
                return fail(error, "Value and Method tracks require a property name");
            if (channel != Channel::Position && channel != Channel::Rotation && channel != Channel::Scale &&
                channel != Channel::Value && channel != Channel::Method && channel != Channel::MorphWeights)
                return fail(error, "track has an unknown channel");
            if (channel == Channel::MorphWeights)
            {
                if (morph_values.size() != keys.size())
                    return fail(error, "morph-weight track has mismatched key and weight counts");
                const size_t nweights = morph_values.empty() ? 0 : morph_values.front().size();
                for (size_t i = 0; i < morph_values.size(); ++i)
                {
                    if (morph_values[i].size() != nweights)
                        return fail(error, "morph-weight track changes weight count");
                    for (float w : morph_values[i])
                        if (!std::isfinite(w)) return fail(error, "morph-weight track contains non-finite weight");
                }
            }
            if (interpolation != Interpolation::Nearest && interpolation != Interpolation::Linear &&
                interpolation != Interpolation::Cubic)
                return fail(error, "track '" + property + "' has an unknown interpolation mode");
            size_t value_type = keys.empty() ? 0 : keys.front().value.index();
            for (size_t i = 0; i < keys.size(); ++i)
            {
                const Keyframe &key = keys[i];
                const std::string at = "track '" + property + "' key " + std::to_string(i);
                if (!std::isfinite(key.time) || key.time < 0.0f) return fail(error, at + " has an invalid time");
                if (i && key.time <= keys[i - 1].time)
                    return fail(error, at + " is not strictly ordered; remove duplicate times and sort keys");
                if (key.value.index() != value_type) return fail(error, at + " changes the track's value type");
                if (!expectedChannelType(channel, key.value)) return fail(error, at + " has the wrong channel value type");
                if (!finiteValue(key.value) || !finiteValue(key.in_tangent) || !finiteValue(key.out_tangent))
                    return fail(error, at + " contains a non-finite value or tangent");
            }
            return true;
        }

        bool AnimationTrack::sampleMorphWeights(float time, std::vector<float> &out_weights) const
        {
            if (channel != Channel::MorphWeights || keys.empty() || morph_values.size() != keys.size())
                return false;
            if (keys.size() == 1 || time <= keys.front().time)
            {
                out_weights = morph_values.front();
                return true;
            }
            if (time >= keys.back().time)
            {
                out_weights = morph_values.back();
                return true;
            }
            auto next = std::upper_bound(keys.begin(), keys.end(), time,
                                         [](float t, const Keyframe &k) { return t < k.time; });
            const size_t ib = (size_t)(next - keys.begin());
            const size_t ia = ib - 1;
            const float dt = keys[ib].time - keys[ia].time;
            const float t = dt > 0.0f ? Math::saturate((time - keys[ia].time) / dt) : 0.0f;
            if (interpolation == Interpolation::Nearest)
            {
                out_weights = (t < 0.5f) ? morph_values[ia] : morph_values[ib];
                return true;
            }
            const auto &va = morph_values[ia];
            const auto &vb = morph_values[ib];
            const size_t count = std::min(va.size(), vb.size());
            out_weights.resize(count);
            if (interpolation == Interpolation::Cubic &&
                morph_out_tangents.size() == keys.size() && morph_in_tangents.size() == keys.size())
            {
                const auto &ma = morph_out_tangents[ia];
                const auto &mb = morph_in_tangents[ib];
                for (size_t j = 0; j < count; ++j)
                {
                    const float m0 = j < ma.size() ? ma[j] : 0.0f;
                    const float m1 = j < mb.size() ? mb[j] : 0.0f;
                    out_weights[j] = hermiteNumber(va[j], m0, vb[j], m1, t, dt);
                }
            }
            else
            {
                for (size_t j = 0; j < count; ++j)
                    out_weights[j] = Math::lerpf(va[j], vb[j], t);
            }
            return true;
        }

        bool AnimationTrack::sample(float time, AnimationValue &out_value) const
        {
            if (keys.empty()) return false;
            if (keys.size() == 1 || time <= keys.front().time)
            {
                out_value = keys.front().value;
                return true;
            }
            if (time >= keys.back().time)
            {
                out_value = keys.back().value;
                return true;
            }
            auto next = std::upper_bound(keys.begin(), keys.end(), time,
                                         [](float t, const Keyframe &k) { return t < k.time; });
            const Keyframe &b = *next;
            const Keyframe &a = *(next - 1);
            const float dt = b.time - a.time;
            const float t = dt > 0.0f ? (time - a.time) / dt : 0.0f;
            out_value = interpolateValue(a.value, b.value, t, interpolation, a.out_tangent, b.in_tangent);
            // interpolateValue's public form has no key spacing; redo cubic here
            // with spacing so tangents retain their documented per-second units.
            if (interpolation == Interpolation::Cubic)
            {
                if (std::holds_alternative<float>(a.value)) out_value = cubicNumber<float>(a.value, b.value, a.out_tangent, b.in_tangent, t, dt);
                else if (std::holds_alternative<Math::Vec2>(a.value)) out_value = cubicNumber<Math::Vec2>(a.value, b.value, a.out_tangent, b.in_tangent, t, dt);
                else if (std::holds_alternative<Math::Vec3>(a.value)) out_value = cubicNumber<Math::Vec3>(a.value, b.value, a.out_tangent, b.in_tangent, t, dt);
                else if (std::holds_alternative<Math::Vec4>(a.value)) out_value = cubicNumber<Math::Vec4>(a.value, b.value, a.out_tangent, b.in_tangent, t, dt);
                else if (std::holds_alternative<Math::Quat>(a.value) && a.value.index() == b.value.index())
                {
                    Math::Quat p0 = std::get<Math::Quat>(a.value).normalized();
                    Math::Quat p1 = std::get<Math::Quat>(b.value).normalized();
                    Math::Quat m0 = std::holds_alternative<Math::Quat>(a.out_tangent) ? std::get<Math::Quat>(a.out_tangent) : Math::Quat(0, 0, 0, 0);
                    Math::Quat m1 = std::holds_alternative<Math::Quat>(b.in_tangent) ? std::get<Math::Quat>(b.in_tangent) : Math::Quat(0, 0, 0, 0);
                    if (dot(p0, p1) < 0.0f)
                    {
                        p1 = negate(p1);
                        m1 = negate(m1);
                    }
                    out_value = asQuat(hermiteNumber(asVec4(p0), asVec4(m0), asVec4(p1), asVec4(m1), t, dt)).normalized();
                }
                else if (std::holds_alternative<Math::Color>(a.value) && a.value.index() == b.value.index())
                {
                    const Math::Vec4 p0 = asVec4(std::get<Math::Color>(a.value));
                    const Math::Vec4 p1 = asVec4(std::get<Math::Color>(b.value));
                    const Math::Vec4 m0 = std::holds_alternative<Math::Color>(a.out_tangent) ? asVec4(std::get<Math::Color>(a.out_tangent)) : Math::Vec4(0.0f);
                    const Math::Vec4 m1 = std::holds_alternative<Math::Color>(b.in_tangent) ? asVec4(std::get<Math::Color>(b.in_tangent)) : Math::Vec4(0.0f);
                    out_value = asColor(hermiteNumber(p0, m0, p1, m1, t, dt));
                }
            }
            return true;
        }

        void AnimationPose::clear()
        {
            nodes.clear();
            properties.clear();
            events.clear();
        }

        void AnimationPose::setProperty(int32_t node_index, const std::string &property, const AnimationValue &value)
        {
            for (PropertyPose &p : properties)
            {
                if (p.node_index == node_index && p.property == property)
                {
                    p.value = value;
                    return;
                }
            }
            properties.push_back(PropertyPose{node_index, property, value});
        }

        const AnimationValue *AnimationPose::findProperty(int32_t node_index, const std::string &property) const
        {
            for (const PropertyPose &p : properties)
                if (p.node_index == node_index && p.property == property) return &p.value;
            return nullptr;
        }

        bool AnimationClip::validate(std::string *error) const
        {
            if (name.empty()) return fail(error, "animation clip name is empty");
            if (!std::isfinite(duration) || duration < 0.0f) return fail(error, "clip '" + name + "' has an invalid duration");
            if (loop_mode != LoopMode::None && loop_mode != LoopMode::Repeat && loop_mode != LoopMode::PingPong)
                return fail(error, "clip '" + name + "' has an unknown loop mode");
            for (size_t i = 0; i < tracks.size(); ++i)
            {
                std::string track_error;
                if (!tracks[i].validate(&track_error))
                    return fail(error, "clip '" + name + "' track " + std::to_string(i) + ": " + track_error);
                for (const Keyframe &key : tracks[i].keys)
                    if (key.time > duration)
                        return fail(error, "clip '" + name + "' has a key beyond its duration");
            }
            for (size_t i = 0; i < events.size(); ++i)
            {
                const AnimationEvent &event = events[i];
                if (event.name.empty()) return fail(error, "clip '" + name + "' event " + std::to_string(i) + " has no name");
                if (!std::isfinite(event.time) || event.time < 0.0f || event.time > duration)
                    return fail(error, "clip '" + name + "' event '" + event.name + "' is outside the clip");
                if (!finiteValue(event.value)) return fail(error, "clip '" + name + "' event '" + event.name + "' has invalid data");
            }
            return true;
        }

        void AnimationClip::sort()
        {
            for (AnimationTrack &track : tracks) track.sortKeys();
            std::stable_sort(events.begin(), events.end(), [](const AnimationEvent &a, const AnimationEvent &b) { return a.time < b.time; });
        }

        float AnimationClip::sampleClippedTime(float time) const
        {
            if (!std::isfinite(time)) return 0.0f;
            return Math::clampf(time, 0.0f, std::max(0.0f, duration));
        }

        float AnimationClip::resolveTime(float time) const
        {
            if (!std::isfinite(time) || duration <= 0.0f) return 0.0f;
            if (loop_mode == LoopMode::None) return sampleClippedTime(time);
            if (loop_mode == LoopMode::Repeat)
            {
                float result = std::fmod(time, duration);
                if (result < 0.0f) result += duration;
                // Preserve exact negative seams as zero too, not as duration.
                if (sameTime(result, duration, 0.0f)) result = 0.0f;
                return result;
            }
            const float period = duration * 2.0f;
            float result = std::fmod(time, period);
            if (result < 0.0f) result += period;
            return result <= duration ? result : period - result;
        }

        AnimationPose AnimationClip::sample(float time, bool include_events) const
        {
            AnimationPose pose;
            const float local_time = resolveTime(time);
            for (const AnimationTrack &track : tracks)
            {
                if (track.channel == Channel::Method) continue;
                if (track.channel == Channel::MorphWeights)
                {
                    std::vector<float> weights;
                    if (track.sampleMorphWeights(local_time, weights))
                    {
                        NodePose &node = pose.nodes[track.node_index];
                        node.morph_weights = std::move(weights);
                        node.mask |= NodePose::MorphMask;
                    }
                    continue;
                }
                AnimationValue value;
                if (!track.sample(local_time, value)) continue;
                if (track.channel == Channel::Value)
                {
                    pose.setProperty(track.node_index, track.property, value);
                    continue;
                }
                NodePose &node = pose.nodes[track.node_index];
                if (track.channel == Channel::Position && std::holds_alternative<Math::Vec3>(value))
                {
                    node.position = std::get<Math::Vec3>(value);
                    node.mask |= NodePose::PositionMask;
                }
                else if (track.channel == Channel::Rotation && std::holds_alternative<Math::Quat>(value))
                {
                    node.rotation = std::get<Math::Quat>(value).normalized();
                    node.mask |= NodePose::RotationMask;
                }
                else if (track.channel == Channel::Scale && std::holds_alternative<Math::Vec3>(value))
                {
                    node.scale = std::get<Math::Vec3>(value);
                    node.mask |= NodePose::ScaleMask;
                }
            }
            if (include_events) appendEventsAt(*this, local_time, pose);
            return pose;
        }

        AnimationPose AnimationClip::sampleNormalized(float normalized_time, bool include_events) const
        {
            return sample(duration * normalized_time, include_events);
        }

        AnimationPose AnimationClip::sampleClipped(float time, bool include_events) const
        {
            // A shallow data copy keeps this const and thread-safe while reusing
            // the regular track sampler with looping temporarily disabled.
            AnimationClip unwrapped = *this;
            unwrapped.loop_mode = LoopMode::None;
            return unwrapped.sample(sampleClippedTime(time), include_events);
        }

        void AnimationClip::collectEvents(float from_time, float to_time,
                                          std::vector<AnimationEvent> &out_events) const
        {
            const std::vector<AnimationEvent> definitions = eventDefinitions(*this);
            if (definitions.empty()) return;
            forEachTimeSegment(*this, from_time, to_time, [&](const TimeSegment &segment) {
                const bool forward = segment.end >= segment.start;
                const float lo = std::min(segment.start, segment.end);
                const float hi = std::max(segment.start, segment.end);
                for (const AnimationEvent &event : definitions)
                {
                    if (event.time < lo || event.time > hi) continue;
                    bool crossed;
                    if (forward)
                        crossed = (event.time > segment.start || (segment.entered_repeat_cycle && sameTime(event.time, segment.start, 0.0f))) &&
                                  event.time <= segment.end;
                    else
                        crossed = event.time >= segment.end && event.time < segment.start;
                    if (crossed) out_events.push_back(event);
                }
            });
        }

        AnimationValue interpolateValue(const AnimationValue &a, const AnimationValue &b, float t,
                                        Interpolation interpolation, const AnimationValue &out_tangent,
                                        const AnimationValue &in_tangent)
        {
            t = Math::saturate(std::isfinite(t) ? t : 0.0f);
            if (a.index() != b.index() || interpolation == Interpolation::Nearest) return t < 0.5f ? a : b;
            if (interpolation == Interpolation::Cubic)
            {
                // With no key spacing available, public cubic interpolation uses dt=1.
                if (std::holds_alternative<float>(a)) return cubicNumber<float>(a, b, out_tangent, in_tangent, t, 1.0f);
                if (std::holds_alternative<Math::Vec2>(a)) return cubicNumber<Math::Vec2>(a, b, out_tangent, in_tangent, t, 1.0f);
                if (std::holds_alternative<Math::Vec3>(a)) return cubicNumber<Math::Vec3>(a, b, out_tangent, in_tangent, t, 1.0f);
                if (std::holds_alternative<Math::Vec4>(a)) return cubicNumber<Math::Vec4>(a, b, out_tangent, in_tangent, t, 1.0f);
            }
            if (const float *x = std::get_if<float>(&a)) return AnimationValue(Math::lerpf(*x, std::get<float>(b), t));
            if (const Math::Vec2 *x = std::get_if<Math::Vec2>(&a)) return AnimationValue(lerpNumber(*x, std::get<Math::Vec2>(b), t));
            if (const Math::Vec3 *x = std::get_if<Math::Vec3>(&a)) return AnimationValue(lerpNumber(*x, std::get<Math::Vec3>(b), t));
            if (const Math::Vec4 *x = std::get_if<Math::Vec4>(&a)) return AnimationValue(lerpNumber(*x, std::get<Math::Vec4>(b), t));
            if (const Math::Color *x = std::get_if<Math::Color>(&a))
            {
                const Math::Vec4 av = asVec4(*x), bv = asVec4(std::get<Math::Color>(b));
                if (interpolation == Interpolation::Cubic)
                {
                    const Math::Vec4 m0 = std::holds_alternative<Math::Color>(out_tangent) ? asVec4(std::get<Math::Color>(out_tangent)) : Math::Vec4(0.0f);
                    const Math::Vec4 m1 = std::holds_alternative<Math::Color>(in_tangent) ? asVec4(std::get<Math::Color>(in_tangent)) : Math::Vec4(0.0f);
                    return AnimationValue(asColor(hermiteNumber(av, m0, bv, m1, t, 1.0f)));
                }
                return AnimationValue(asColor(lerpNumber(av, bv, t)));
            }
            if (const Math::Quat *x = std::get_if<Math::Quat>(&a))
            {
                Math::Quat qa = x->normalized(), qb = std::get<Math::Quat>(b).normalized();
                if (interpolation == Interpolation::Cubic)
                {
                    Math::Quat m0 = std::holds_alternative<Math::Quat>(out_tangent) ? std::get<Math::Quat>(out_tangent) : Math::Quat(0, 0, 0, 0);
                    Math::Quat m1 = std::holds_alternative<Math::Quat>(in_tangent) ? std::get<Math::Quat>(in_tangent) : Math::Quat(0, 0, 0, 0);
                    if (dot(qa, qb) < 0.0f)
                    {
                        qb = negate(qb);
                        m1 = negate(m1);
                    }
                    return AnimationValue(asQuat(hermiteNumber(asVec4(qa), asVec4(m0), asVec4(qb), asVec4(m1), t, 1.0f)).normalized());
                }
                return AnimationValue(Math::Quat::slerp(qa, qb, t).normalized());
            }
            // bool, integer and string values are discrete even in Linear mode.
            return t < 0.5f ? a : b;
        }

        AnimationPose blendWeightedPoses(const std::vector<WeightedPose> &poses, const AnimationPose &rest_pose)
        {
            struct Source
            {
                const AnimationPose *pose;
                float weight;
            };
            std::vector<Source> sources;
            float sum = 0.0f;
            for (const WeightedPose &p : poses)
            {
                if (!p.pose || !std::isfinite(p.weight) || p.weight <= 0.0f) continue;
                sources.push_back(Source{p.pose, p.weight});
                sum += p.weight;
            }
            float rest_weight = 1.0f;
            if (sum >= 1.0f && sum > 0.0f)
            {
                for (Source &s : sources) s.weight /= sum;
                rest_weight = 0.0f;
            }
            else rest_weight = 1.0f - sum;

            AnimationPose out;
            std::set<int32_t> node_indices;
            for (const auto &n : rest_pose.nodes) node_indices.insert(n.first);
            for (const Source &s : sources)
                for (const auto &n : s.pose->nodes) node_indices.insert(n.first);

            for (int32_t index : node_indices)
            {
                auto rest_it = rest_pose.nodes.find(index);
                const NodePose *rest = rest_it == rest_pose.nodes.end() ? nullptr : &rest_it->second;
                NodePose result;
                for (Channel channel : {Channel::Position, Channel::Scale})
                {
                    const uint8_t mask = channelMask(channel);
                    Math::Vec3 accumulated(0.0f);
                    float weight_sum = 0.0f;
                    auto accumulate = [&](const Math::Vec3 &v, float w) {
                        accumulated += v * w;
                        weight_sum += w;
                    };
                    if (rest && (rest->mask & mask) && rest_weight > 0.0f)
                        accumulate(channelVec3(*rest, channel), rest_weight);
                    for (const Source &s : sources)
                    {
                        auto it = s.pose->nodes.find(index);
                        const NodePose *node = it == s.pose->nodes.end() ? nullptr : &it->second;
                        if (node && (node->mask & mask)) accumulate(channelVec3(*node, channel), s.weight);
                        else if (rest && (rest->mask & mask)) accumulate(channelVec3(*rest, channel), s.weight);
                    }
                    if (weight_sum > 1e-8f)
                    {
                        setChannelVec3(result, channel, accumulated / weight_sum);
                        result.mask |= mask;
                    }
                }
                // Normalized quaternion accumulation, with every quaternion in
                // the hemisphere of the first contribution (shortest path).
                {
                    Math::Vec4 accumulated(0.0f);
                    float weight_sum = 0.0f;
                    bool first = true;
                    Math::Quat reference = Math::Quat::identity();
                    auto accumulate = [&](const Math::Quat &input, float w) {
                        Math::Quat q = input.normalized();
                        if (first)
                        {
                            reference = q;
                            first = false;
                        }
                        if (dot(reference, q) < 0.0f) q = negate(q);
                        accumulated += asVec4(q) * w;
                        weight_sum += w;
                    };
                    if (rest && (rest->mask & NodePose::RotationMask) && rest_weight > 0.0f) accumulate(rest->rotation, rest_weight);
                    for (const Source &s : sources)
                    {
                        auto it = s.pose->nodes.find(index);
                        const NodePose *node = it == s.pose->nodes.end() ? nullptr : &it->second;
                        if (node && (node->mask & NodePose::RotationMask)) accumulate(node->rotation, s.weight);
                        else if (rest && (rest->mask & NodePose::RotationMask)) accumulate(rest->rotation, s.weight);
                    }
                    if (weight_sum > 1e-8f)
                    {
                        result.rotation = asQuat(accumulated).normalized();
                        result.mask |= NodePose::RotationMask;
                    }
                }
                // Morph target weights blending
                {
                    size_t nweights = 0;
                    if (rest && (rest->mask & NodePose::MorphMask)) nweights = std::max(nweights, rest->morph_weights.size());
                    for (const Source &s : sources)
                    {
                        auto it = s.pose->nodes.find(index);
                        if (it != s.pose->nodes.end() && (it->second.mask & NodePose::MorphMask))
                            nweights = std::max(nweights, it->second.morph_weights.size());
                    }
                    if (nweights > 0)
                    {
                        std::vector<float> acc(nweights, 0.0f);
                        float weight_sum = 0.0f;
                        auto add_w = [&](const std::vector<float> &mw, float w) {
                            for (size_t j = 0; j < nweights && j < mw.size(); ++j) acc[j] += mw[j] * w;
                            weight_sum += w;
                        };
                        if (rest && (rest->mask & NodePose::MorphMask) && rest_weight > 0.0f)
                            add_w(rest->morph_weights, rest_weight);
                        for (const Source &s : sources)
                        {
                            auto it = s.pose->nodes.find(index);
                            const NodePose *node = it == s.pose->nodes.end() ? nullptr : &it->second;
                            if (node && (node->mask & NodePose::MorphMask)) add_w(node->morph_weights, s.weight);
                            else if (rest && (rest->mask & NodePose::MorphMask)) add_w(rest->morph_weights, s.weight);
                        }
                        if (weight_sum > 1e-8f)
                        {
                            for (float &v : acc) v /= weight_sum;
                            result.morph_weights = std::move(acc);
                            result.mask |= NodePose::MorphMask;
                        }
                    }
                }
                if (result.mask) out.nodes[index] = result;
            }

            std::vector<PropertyPose> keys = rest_pose.properties;
            for (const Source &s : sources)
            {
                for (const PropertyPose &p : s.pose->properties)
                {
                    bool exists = false;
                    for (const PropertyPose &key : keys)
                        if (key.node_index == p.node_index && key.property == p.property) { exists = true; break; }
                    if (!exists) keys.push_back(PropertyPose{p.node_index, p.property, p.value});
                }
            }
            for (const PropertyPose &key : keys)
            {
                const AnimationValue *rest = rest_pose.findProperty(key.node_index, key.property);
                AnimationValue accumulated = key.value;
                float weight_sum = 0.0f;
                bool has_value = false;
                auto accumulate = [&](const AnimationValue &v, float w) {
                    if (!has_value)
                    {
                        accumulated = v;
                        has_value = true;
                    }
                    else if (accumulated.index() == v.index())
                        accumulated = interpolateValue(accumulated, v, w / (weight_sum + w), Interpolation::Linear);
                    else if (w > weight_sum) accumulated = v;
                    weight_sum += w;
                };
                if (rest && rest_weight > 0.0f) accumulate(*rest, rest_weight);
                for (const Source &s : sources)
                {
                    const AnimationValue *v = s.pose->findProperty(key.node_index, key.property);
                    if (v) accumulate(*v, s.weight);
                    else if (rest) accumulate(*rest, s.weight);
                }
                if (has_value && weight_sum > 0.0f) out.setProperty(key.node_index, key.property, accumulated);
            }
            for (const Source &s : sources)
                out.events.insert(out.events.end(), s.pose->events.begin(), s.pose->events.end());
            return out;
        }

        AnimationPose blendPoses(const AnimationPose &a, const AnimationPose &b, float t)
        {
            t = Math::saturate(std::isfinite(t) ? t : 0.0f);
            return blendWeightedPoses({WeightedPose{&a, 1.0f - t}, WeightedPose{&b, t}});
        }

        AnimationPose additiveBlend(const AnimationPose &base, const AnimationPose &animated,
                                    const AnimationPose &reference, float weight)
        {
            AnimationPose out = base;
            if (!std::isfinite(weight)) weight = 0.0f;
            for (const auto &entry : animated.nodes)
            {
                const int32_t index = entry.first;
                const NodePose &a = entry.second;
                auto ref_it = reference.nodes.find(index);
                if (ref_it == reference.nodes.end()) continue;
                const NodePose &r = ref_it->second;
                NodePose &dst = out.nodes[index];
                if ((a.mask & NodePose::PositionMask) && (r.mask & NodePose::PositionMask))
                {
                    const Math::Vec3 origin = (dst.mask & NodePose::PositionMask) ? dst.position : r.position;
                    dst.position = origin + (a.position - r.position) * weight;
                    dst.mask |= NodePose::PositionMask;
                }
                if ((a.mask & NodePose::RotationMask) && (r.mask & NodePose::RotationMask))
                {
                    const Math::Quat origin = (dst.mask & NodePose::RotationMask) ? dst.rotation : r.rotation;
                    const Math::Quat delta = r.rotation.normalized().inverse() * a.rotation.normalized();
                    dst.rotation = (origin * Math::Quat::slerp(Math::Quat::identity(), delta.normalized(), weight)).normalized();
                    dst.mask |= NodePose::RotationMask;
                }
                if ((a.mask & NodePose::ScaleMask) && (r.mask & NodePose::ScaleMask))
                {
                    const Math::Vec3 origin = (dst.mask & NodePose::ScaleMask) ? dst.scale : r.scale;
                    dst.scale = origin + (a.scale - r.scale) * weight;
                    dst.mask |= NodePose::ScaleMask;
                }
            }
            for (const PropertyPose &a : animated.properties)
            {
                const AnimationValue *r = reference.findProperty(a.node_index, a.property);
                if (!r || r->index() != a.value.index()) continue;
                const AnimationValue *b = base.findProperty(a.node_index, a.property);
                if (!additiveValue(a.value))
                {
                    if (weight >= 0.5f) out.setProperty(a.node_index, a.property, a.value);
                    continue;
                }
                if (std::holds_alternative<Math::Quat>(a.value))
                {
                    const Math::Quat origin = b ? std::get<Math::Quat>(*b) : std::get<Math::Quat>(*r);
                    const Math::Quat delta = std::get<Math::Quat>(*r).normalized().inverse() * std::get<Math::Quat>(a.value).normalized();
                    out.setProperty(a.node_index, a.property,
                                    (origin * Math::Quat::slerp(Math::Quat::identity(), delta.normalized(), weight)).normalized());
                    continue;
                }
                const AnimationValue origin = b ? *b : *r;
                const AnimationValue delta = addValues(a.value, scaleValue(*r, -1.0f));
                out.setProperty(a.node_index, a.property, addValues(origin, scaleValue(delta, weight)));
            }
            out.events.insert(out.events.end(), animated.events.begin(), animated.events.end());
            return out;
        }

        bool AnimationLibrary::add(const ClipPtr &clip, std::string *error)
        {
            if (!clip) return fail(error, "cannot add a null animation clip");
            std::string validation_error;
            if (!clip->validate(&validation_error)) return fail(error, validation_error);
            if (clips_.find(clip->name) != clips_.end()) return fail(error, "animation clip '" + clip->name + "' already exists");
            clips_[clip->name] = clip;
            return true;
        }

        AnimationLibrary::ClipPtr AnimationLibrary::create(const std::string &name, std::string *error)
        {
            if (name.empty())
            {
                fail(error, "animation clip name is empty");
                return nullptr;
            }
            if (contains(name))
            {
                fail(error, "animation clip '" + name + "' already exists");
                return nullptr;
            }
            ClipPtr clip = std::make_shared<AnimationClip>();
            clip->name = name;
            clips_[name] = clip;
            return clip;
        }

        AnimationLibrary::ConstClipPtr AnimationLibrary::find(const std::string &name) const
        {
            auto it = clips_.find(name);
            return it == clips_.end() ? ConstClipPtr() : it->second;
        }

        AnimationLibrary::ClipPtr AnimationLibrary::findMutable(const std::string &name)
        {
            auto it = clips_.find(name);
            return it == clips_.end() ? ClipPtr() : it->second;
        }

        bool AnimationLibrary::remove(const std::string &name) { return clips_.erase(name) != 0; }
        bool AnimationLibrary::contains(const std::string &name) const { return clips_.find(name) != clips_.end(); }

        std::vector<std::string> AnimationLibrary::names() const
        {
            std::vector<std::string> result;
            result.reserve(clips_.size());
            for (const auto &entry : clips_) result.push_back(entry.first);
            std::sort(result.begin(), result.end());
            return result;
        }
    } // namespace Animation
} // namespace Genesis
