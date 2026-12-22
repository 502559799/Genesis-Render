#include "animation/animation_tree.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <limits>
#include <unordered_set>

namespace Genesis
{
    namespace Animation
    {
        AnimationPose ClipNode::evaluate(AnimationTree &tree, float dt)
        {
            AnimationPose pose;
            const float old_time = time;
            AnimationLibrary::ConstClipPtr clip_resource;
            if (tree.library())
            {
                clip_resource = tree.library()->find(clip);
                if (clip_resource) pose = clip_resource->sample(time, false);
            }
            if (std::isfinite(dt) && std::isfinite(speed)) time += dt * speed;
            if (clip_resource && time != old_time)
                clip_resource->collectEvents(old_time, time, pose.events);
            return pose;
        }

        bool ClipNode::validate(std::string *error) const
        {
            if (clip.empty() || !std::isfinite(speed)) { if (error) *error = "ClipNode requires a clip and finite speed"; return false; }
            return true;
        }

        AnimationPose Blend2Node::evaluate(AnimationTree &tree, float dt)
        {
            if (!a || !b) return AnimationPose();
            AnimationPose left = a->evaluate(tree, dt), right = b->evaluate(tree, dt);
            const float raw_w = (!weight_parameter.empty() && tree.hasParameter(weight_parameter))
                ? tree.getParameter(weight_parameter, weight)
                : weight;
            const float w = Math::saturate(std::isfinite(raw_w) ? raw_w : 0.0f);
            if (!filter_enabled)
            {
                AnimationPose out = blendPoses(left, right, w);
                out.events = (w < 0.5f) ? std::move(left.events) : std::move(right.events);
                return out;
            }
            AnimationPose out = left;
            if (w > 1e-5f && !bone_mask.empty())
            {
                std::unordered_set<int32_t> allowed(bone_mask.begin(), bone_mask.end());
                AnimationPose sub_l, sub_r;
                for (int32_t idx : allowed)
                {
                    auto it_l = left.nodes.find(idx);
                    auto it_r = right.nodes.find(idx);
                    if (it_l != left.nodes.end()) sub_l.nodes[idx] = it_l->second;
                    if (it_r != right.nodes.end()) sub_r.nodes[idx] = it_r->second;
                }
                AnimationPose masked = blendPoses(sub_l, sub_r, w);
                for (const auto &kv : masked.nodes) out.nodes[kv.first] = kv.second;
            }
            out.events = left.events;
            if (w >= 0.25f)
                out.events.insert(out.events.end(), right.events.begin(), right.events.end());
            return out;
        }

        bool Blend2Node::validate(std::string *error) const
        {
            if (!a || !b) { if (error) *error = "Blend2Node has a missing input"; return false; }
            if (!std::isfinite(weight)) { if (error) *error = "Blend2Node requires finite weight"; return false; }
            return a->validate(error) && b->validate(error);
        }

        AnimationPose Add2Node::evaluate(AnimationTree &tree, float dt)
        {
            if (!base || !additive || !reference) return AnimationPose();
            const float raw_w = (!weight_parameter.empty() && tree.hasParameter(weight_parameter))
                ? tree.getParameter(weight_parameter, weight)
                : weight;
            const float w = std::isfinite(raw_w) ? raw_w : 0.0f;
            AnimationPose b = base->evaluate(tree, dt), a = additive->evaluate(tree, dt), r = reference->evaluate(tree, 0.0f);
            AnimationPose out;
            if (!filter_enabled)
            {
                out = additiveBlend(b, a, r, w);
            }
            else
            {
                std::unordered_set<int32_t> allowed(bone_mask.begin(), bone_mask.end());
                AnimationPose fa, fr;
                for (const auto &kv : a.nodes)
                    if (allowed.count(kv.first)) fa.nodes[kv.first] = kv.second;
                for (const auto &kv : r.nodes)
                    if (allowed.count(kv.first)) fr.nodes[kv.first] = kv.second;
                out = additiveBlend(b, fa, fr, w);
            }
            out.events = b.events;
            if (std::fabs(w) >= 0.25f)
                out.events.insert(out.events.end(), a.events.begin(), a.events.end());
            return out;
        }

        bool Add2Node::validate(std::string *error) const
        {
            if (!base || !additive || !reference) { if (error) *error = "Add2Node has a missing input"; return false; }
            if (!std::isfinite(weight)) { if (error) *error = "Add2Node requires finite weight"; return false; }
            return base->validate(error) && additive->validate(error) && reference->validate(error);
        }

        void BlendSpace1DNode::addPoint(float pos, std::shared_ptr<AnimationNode> node)
        {
            points.push_back({pos, std::move(node)});
            std::stable_sort(points.begin(), points.end(),
                             [](const Point &a, const Point &b) { return a.pos < b.pos; });
        }

        AnimationPose BlendSpace1DNode::evaluate(AnimationTree &tree, float dt)
        {
            if (points.empty()) return AnimationPose();
            std::vector<const Point *> sorted;
            sorted.reserve(points.size());
            for (const Point &pt : points)
                if (pt.node && std::isfinite(pt.pos)) sorted.push_back(&pt);
            if (sorted.empty()) return AnimationPose();
            std::stable_sort(sorted.begin(), sorted.end(),
                             [](const Point *a, const Point *b) { return a->pos < b->pos; });

            const float value = (!parameter.empty() && tree.hasParameter(parameter))
                ? tree.getParameter(parameter, position)
                : position;
            if (sorted.size() == 1 || value <= sorted.front()->pos)
                return sorted.front()->node->evaluate(tree, dt);
            if (value >= sorted.back()->pos)
                return sorted.back()->node->evaluate(tree, dt);

            for (size_t i = 0; i + 1 < sorted.size(); ++i)
            {
                const Point *lo = sorted[i];
                const Point *hi = sorted[i + 1];
                if (value >= lo->pos && value <= hi->pos)
                {
                    const float span = hi->pos - lo->pos;
                    if (span <= 1e-6f) return hi->node->evaluate(tree, dt);
                    const float t = Math::saturate((value - lo->pos) / span);
                    if (t <= 1e-5f) return lo->node->evaluate(tree, dt);
                    if (t >= 1.0f - 1e-5f) return hi->node->evaluate(tree, dt);
                    AnimationPose pose_a = lo->node->evaluate(tree, dt);
                    AnimationPose pose_b = hi->node->evaluate(tree, dt);
                    AnimationPose blended = blendPoses(pose_a, pose_b, t);
                    blended.events = (t < 0.5f) ? std::move(pose_a.events) : std::move(pose_b.events);
                    return blended;
                }
            }
            return sorted.back()->node->evaluate(tree, dt);
        }

        bool BlendSpace1DNode::validate(std::string *error) const
        {
            if (points.empty() || !std::isfinite(position))
            {
                if (error) *error = "BlendSpace1DNode requires at least one point and finite position";
                return false;
            }
            for (const Point &pt : points)
            {
                if (!pt.node || !std::isfinite(pt.pos))
                {
                    if (error) *error = "BlendSpace1DNode point requires a valid node and finite position";
                    return false;
                }
                if (!pt.node->validate(error)) return false;
            }
            return true;
        }

        void BlendSpace2DNode::addPoint(const Math::Vec2 &pos, std::shared_ptr<AnimationNode> node)
        {
            points.push_back({pos, std::move(node)});
        }

        AnimationPose BlendSpace2DNode::evaluate(AnimationTree &tree, float dt)
        {
            if (points.empty()) return AnimationPose();
            const float x = (!parameter_x.empty() && tree.hasParameter(parameter_x))
                ? tree.getParameter(parameter_x, position.x)
                : position.x;
            const float y = (!parameter_y.empty() && tree.hasParameter(parameter_y))
                ? tree.getParameter(parameter_y, position.y)
                : position.y;
            const Math::Vec2 sample_pos(std::isfinite(x) ? x : 0.0f, std::isfinite(y) ? y : 0.0f);

            struct Candidate
            {
                const Point *pt = nullptr;
                float dist_sq = 0.0f;
                float weight = 0.0f;
            };
            std::vector<Candidate> candidates;
            candidates.reserve(points.size());
            int exact_idx = -1;
            for (const Point &pt : points)
            {
                if (!pt.node || !std::isfinite(pt.pos.x) || !std::isfinite(pt.pos.y)) continue;
                const float dx = sample_pos.x - pt.pos.x;
                const float dy = sample_pos.y - pt.pos.y;
                const float d2 = dx * dx + dy * dy;
                if (exact_idx < 0 && d2 <= 1e-8f) exact_idx = (int)candidates.size();
                candidates.push_back({&pt, d2, 0.0f});
            }
            if (candidates.empty()) return AnimationPose();
            if (candidates.size() == 1) return candidates[0].pt->node->evaluate(tree, dt);

            float weight_sum = 0.0f;
            size_t dominant = 0;
            float best_w = -1.0f;
            if (exact_idx >= 0)
            {
                candidates[(size_t)exact_idx].weight = 1.0f;
                weight_sum = 1.0f;
                dominant = (size_t)exact_idx;
                best_w = 1.0f;
            }
            else
            {
                for (size_t i = 0; i < candidates.size(); ++i)
                {
                    const float w = 1.0f / (candidates[i].dist_sq + 1e-5f);
                    candidates[i].weight = w;
                    weight_sum += w;
                    if (w > best_w) { best_w = w; dominant = i; }
                }
            }
            if (weight_sum <= 1e-8f) return candidates[0].pt->node->evaluate(tree, dt);

            std::vector<AnimationPose> poses(candidates.size());
            std::vector<WeightedPose> weighted;
            weighted.reserve(candidates.size());
            for (size_t i = 0; i < candidates.size(); ++i)
            {
                const float norm_w = candidates[i].weight / weight_sum;
                poses[i] = candidates[i].pt->node->evaluate(tree, dt);
                if (norm_w > 1e-4f)
                    weighted.push_back({&poses[i], norm_w});
            }
            if (weighted.empty()) return poses[dominant];
            AnimationPose out = blendWeightedPoses(weighted);
            out.events = std::move(poses[dominant].events);
            return out;
        }

        bool BlendSpace2DNode::validate(std::string *error) const
        {
            if (points.empty() || !std::isfinite(position.x) || !std::isfinite(position.y))
            {
                if (error) *error = "BlendSpace2DNode requires at least one point and finite position";
                return false;
            }
            for (const Point &pt : points)
            {
                if (!pt.node || !std::isfinite(pt.pos.x) || !std::isfinite(pt.pos.y))
                {
                    if (error) *error = "BlendSpace2DNode point requires a valid node and finite position";
                    return false;
                }
                if (!pt.node->validate(error)) return false;
            }
            return true;
        }

        namespace
        {
            void resetNodeTimes(const std::shared_ptr<AnimationNode> &node, int depth = 0)
            {
                if (!node || depth > 16) return;
                if (auto *clip = dynamic_cast<ClipNode *>(node.get())) { clip->time = 0.0f; return; }
                if (auto *b2 = dynamic_cast<Blend2Node *>(node.get()))
                {
                    resetNodeTimes(b2->a, depth + 1);
                    resetNodeTimes(b2->b, depth + 1);
                    return;
                }
                if (auto *a2 = dynamic_cast<Add2Node *>(node.get()))
                {
                    resetNodeTimes(a2->base, depth + 1);
                    resetNodeTimes(a2->additive, depth + 1);
                    return;
                }
                if (auto *bs1 = dynamic_cast<BlendSpace1DNode *>(node.get()))
                {
                    for (auto &pt : bs1->points) resetNodeTimes(pt.node, depth + 1);
                    return;
                }
                if (auto *bs2 = dynamic_cast<BlendSpace2DNode *>(node.get()))
                {
                    for (auto &pt : bs2->points) resetNodeTimes(pt.node, depth + 1);
                    return;
                }
            }

            bool statePlayable(const AnimationState *state, const AnimationLibrary &library)
            {
                if (!state) return false;
                if (state->motion) return true;
                return !state->clip.empty() && library.find(state->clip) != nullptr;
            }
        } // namespace

        const AnimationState *AnimationStateMachine::findState(const std::string &name) const
        {
            for (const AnimationState &state : states) if (state.name == name) return &state;
            return nullptr;
        }

        bool AnimationStateMachine::start(const std::string &state, const AnimationLibrary &library)
        {
            const AnimationState *entry = findState(state);
            if (!statePlayable(entry, library)) return false;
            current_ = state;
            previous_.clear();
            route_.clear();
            state_time_ = previous_time_ = fade_time_ = fade_duration_ = 0.0f;
            if (entry->motion) resetNodeTimes(entry->motion);
            return true;
        }

        bool AnimationStateMachine::travel(const std::string &target)
        {
            route_.clear();
            if (!findState(target) || current_.empty()) return false;
            if (target == current_) return true;
            std::unordered_map<std::string, float> distance;
            std::unordered_map<std::string, std::string> previous;
            for (const auto &state : states) distance[state.name] = std::numeric_limits<float>::infinity();
            distance[current_] = 0.0f;
            // Small graphs are clearer with a simple Dijkstra implementation.
            std::unordered_set<std::string> visited;
            while (true)
            {
                std::string node;
                float best = std::numeric_limits<float>::infinity();
                for (const auto &entry : distance)
                    if (!visited.count(entry.first) && entry.second < best) { node = entry.first; best = entry.second; }
                if (node.empty()) break;
                if (node == target) break;
                visited.insert(node);
                for (const AnimationTransition &transition : transitions)
                {
                    const bool matches_from = (transition.from == node || (transition.from == "*" && transition.to != node));
                    if (!matches_from || transition.advance_mode == AdvanceMode::Disabled || !findState(transition.to)) continue;
                    const float cost = best + (float)std::max(0, transition.priority);
                    if (cost < distance[transition.to])
                    {
                        distance[transition.to] = cost;
                        previous[transition.to] = node;
                    }
                }
            }
            if (!std::isfinite(distance[target])) return false;
            std::vector<std::string> reversed;
            for (std::string node = target; node != current_; node = previous[node])
            {
                reversed.push_back(node);
                if (!previous.count(node)) return false;
            }
            route_.assign(reversed.rbegin(), reversed.rend());
            return true;
        }

        bool AnimationStateMachine::conditionPassed(const AnimationTransition &transition)
        {
            if (transition.condition.empty()) return true;
            auto trim = [](const std::string &s) -> std::string
            {
                size_t b = 0, e = s.size();
                while (b < e && (s[b] == ' ' || s[b] == '\t')) ++b;
                while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t')) --e;
                return s.substr(b, e - b);
            };
            const std::string expr = trim(transition.condition);
            if (!expr.empty() && expr[0] == '!')
            {
                const std::string inner = trim(expr.substr(1));
                auto cond = conditions_.find(inner);
                return (cond == conditions_.end() || !cond->second) && triggers_.count(inner) == 0;
            }
            static const char *const kOps[] = {">=", "<=", "==", "!=", ">", "<"};
            for (const char *op : kOps)
            {
                const std::string op_str(op);
                const size_t pos = expr.find(op_str);
                if (pos != std::string::npos)
                {
                    const std::string lhs = trim(expr.substr(0, pos));
                    const std::string rhs = trim(expr.substr(pos + op_str.size()));
                    char *end_ptr = nullptr;
                    const float rhs_val = std::strtof(rhs.c_str(), &end_ptr);
                    if (!lhs.empty() && end_ptr && *end_ptr == '\0' && std::isfinite(rhs_val))
                    {
                        const float lhs_val = getFloat(lhs, 0.0f);
                        if (op_str == ">=") return lhs_val >= rhs_val;
                        if (op_str == "<=") return lhs_val <= rhs_val;
                        if (op_str == "==") return std::fabs(lhs_val - rhs_val) <= 1e-5f;
                        if (op_str == "!=") return std::fabs(lhs_val - rhs_val) > 1e-5f;
                        if (op_str == ">") return lhs_val > rhs_val;
                        if (op_str == "<") return lhs_val < rhs_val;
                    }
                    break;
                }
            }
            auto condition = conditions_.find(expr);
            if (condition != conditions_.end() && condition->second) return true;
            return triggers_.count(expr) != 0;
        }

        bool AnimationStateMachine::beginTransition(const std::string &target, const AnimationTransition &transition,
                                                    const AnimationLibrary &library)
        {
            const AnimationState *state = findState(target);
            if (!statePlayable(state, library)) return false;
            previous_ = current_;
            previous_time_ = state_time_;
            current_ = target;
            state_time_ = (transition.mode == TransitionMode::Sync || !transition.reset) ? previous_time_ : 0.0f;
            if (state->motion && transition.reset && transition.mode != TransitionMode::Sync)
                resetNodeTimes(state->motion);
            fade_duration_ = std::max(0.0f, transition.duration);
            fade_time_ = 0.0f;
            if (fade_duration_ <= 0.0f) previous_.clear();
            if (!transition.condition.empty()) triggers_.erase(transition.condition);
            return true;
        }

        AnimationPose AnimationStateMachine::evaluate(const AnimationLibrary &library, float dt)
        {
            return evaluateImpl(library, nullptr, dt);
        }

        AnimationPose AnimationStateMachine::evaluate(AnimationTree &tree, float dt)
        {
            if (!tree.library()) return AnimationPose();
            return evaluateImpl(*tree.library(), &tree, dt);
        }

        AnimationPose AnimationStateMachine::evaluateImpl(const AnimationLibrary &library, AnimationTree *tree, float dt)
        {
            if (current_.empty() && !states.empty()) start(states.front().name, library);
            const AnimationState *current = findState(current_);
            if (!statePlayable(current, library)) return AnimationPose();
            auto resolveClip = [&](const AnimationState *st) -> AnimationLibrary::ConstClipPtr {
                if (!st) return nullptr;
                if (!st->motion) return library.find(st->clip);
                if (auto *cn = dynamic_cast<ClipNode *>(st->motion.get())) return library.find(cn->clip);
                return nullptr;
            };
            auto current_clip = resolveClip(current);

            // At most eight immediate transitions per evaluation. A crossfade
            // blocks further transitions until it has completed.
            for (uint32_t guard = 0; guard < 8 && previous_.empty(); ++guard)
            {
                const AnimationTransition *selected = nullptr;
                bool from_route = false;
                if (!route_.empty())
                {
                    for (const AnimationTransition &transition : transitions)
                        if ((transition.from == current_ || (transition.from == "*" && transition.to != current_)) &&
                            transition.to == route_.front() &&
                            transition.advance_mode != AdvanceMode::Disabled &&
                            (!selected || transition.priority < selected->priority)) selected = &transition;
                    from_route = true;
                }
                else
                {
                    for (const AnimationTransition &transition : transitions)
                        if ((transition.from == current_ || (transition.from == "*" && transition.to != current_)) &&
                            transition.advance_mode == AdvanceMode::Auto &&
                            conditionPassed(transition) && (!selected || transition.priority < selected->priority)) selected = &transition;
                }
                if (!selected) break;
                if (selected->mode == TransitionMode::AtEnd)
                {
                    if (!current_clip) break;
                    const float threshold = std::max(0.0f, current_clip->duration - selected->duration);
                    if (std::fabs(state_time_) + 1e-5f < threshold) break;
                }
                const std::string destination = selected->to;
                if (!beginTransition(destination, *selected, library)) break;
                if (from_route && !route_.empty()) route_.erase(route_.begin());
                current = findState(current_);
                if (!statePlayable(current, library)) break;
                current_clip = resolveClip(current);
                if (!previous_.empty()) break;
            }

            AnimationPose pose;
            std::vector<AnimationEvent> cur_events;
            if (current->motion && tree)
            {
                pose = current->motion->evaluate(*tree, dt * current->speed);
                cur_events = std::move(pose.events);
            }
            else if (current_clip)
            {
                pose = current_clip->sample(state_time_, false);
            }

            if (!previous_.empty())
            {
                const AnimationState *previous = findState(previous_);
                if (previous)
                {
                    AnimationPose old_pose;
                    bool have_old = false;
                    if (previous->motion && tree)
                    {
                        old_pose = previous->motion->evaluate(*tree, dt * previous->speed);
                        have_old = true;
                    }
                    else if (auto previous_clip = library.find(previous->clip))
                    {
                        old_pose = previous_clip->sample(previous_time_, false);
                        have_old = true;
                    }
                    if (have_old)
                    {
                        const float tw = transitionWeight();
                        pose = blendPoses(old_pose, pose, tw);
                        if (tw < 0.5f && !old_pose.events.empty())
                            cur_events = std::move(old_pose.events);
                    }
                }
            }
            const float old_state_time = state_time_;
            state_time_ += dt * current->speed;
            if (!current->motion && current_clip)
                current_clip->collectEvents(old_state_time, state_time_, cur_events);
            pose.events = std::move(cur_events);
            if (!previous_.empty())
            {
                previous_time_ += dt;
                fade_time_ += dt;
                if (fade_time_ >= fade_duration_) previous_.clear();
            }
            return pose;
        }

        float AnimationStateMachine::transitionWeight() const
        {
            return previous_.empty() ? 1.0f : Math::saturate(fade_time_ / std::max(1e-6f, fade_duration_));
        }

        bool AnimationStateMachine::validate(std::string *error) const
        {
            for (size_t i = 0; i < states.size(); ++i)
            {
                const bool has_source = !states[i].clip.empty() || states[i].motion != nullptr;
                if (states[i].name.empty() || !has_source || !std::isfinite(states[i].speed))
                { if (error) *error = "state requires a name, clip or motion node, and finite speed"; return false; }
                if (states[i].motion && !states[i].motion->validate(error)) return false;
                for (size_t j = 0; j < i; ++j)
                    if (states[i].name == states[j].name) { if (error) *error = "duplicate state name"; return false; }
            }
            for (const AnimationTransition &transition : transitions)
                if ((transition.from != "*" && !findState(transition.from)) || !findState(transition.to) ||
                    transition.duration < 0.0f || transition.priority < 0)
                { if (error) *error = "invalid transition endpoint, duration or priority"; return false; }
            return true;
        }

        AnimationPose StateMachineNode::evaluate(AnimationTree &tree, float dt)
        {
            if (!tree.library()) return AnimationPose();
            if (machine.currentState().empty() && !tree.initial_state.empty())
                machine.start(tree.initial_state, *tree.library());
            for (const auto &kv : tree.parameters())
                machine.setFloat(kv.first, kv.second);
            for (const auto &kv : tree.boolParameters())
                machine.setCondition(kv.first, kv.second);
            std::vector<std::string> pushed_triggers;
            for (const auto &trig : tree.triggers())
            {
                machine.trigger(trig);
                pushed_triggers.push_back(trig);
            }
            AnimationPose pose = machine.evaluate(tree, dt);
            for (const std::string &trig : pushed_triggers)
                if (!machine.hasTrigger(trig)) tree.clearTrigger(trig);
            return pose;
        }

        bool StateMachineNode::validate(std::string *error) const { return machine.validate(error); }

        void AnimationTree::setClipEvents(const std::string &clip_name, std::vector<AnimationEvent> events)
        {
            if (clip_name.empty()) return;
            if (events.empty()) clip_events_.erase(clip_name);
            else clip_events_[clip_name] = std::move(events);
            ++clip_events_revision_;
        }

        void AnimationTree::clearClipEvents(const std::string &clip_name)
        {
            if (clip_events_.erase(clip_name) > 0) ++clip_events_revision_;
        }

        AnimationPose AnimationTree::advance(float dt)
        {
            if (!active || !root || evaluating_) return AnimationPose();
            evaluating_ = true;
            AnimationPose result = root->evaluate(*this, dt);
            evaluating_ = false;
            return result;
        }

        bool AnimationTree::validate(std::string *error) const
        {
            if (!root) { if (error) *error = "AnimationTree has no root"; return false; }
            std::unordered_set<const AnimationNode *> visiting, visited;
            std::function<bool(const std::shared_ptr<AnimationNode> &)> acyclic =
                [&](const std::shared_ptr<AnimationNode> &node)
            {
                if (!node || visited.count(node.get())) return true;
                if (visiting.count(node.get()))
                {
                    if (error) *error = "AnimationTree contains a node cycle";
                    return false;
                }
                visiting.insert(node.get());
                if (auto *blend = dynamic_cast<Blend2Node *>(node.get()))
                {
                    if (!acyclic(blend->a) || !acyclic(blend->b)) return false;
                }
                else if (auto *add = dynamic_cast<Add2Node *>(node.get()))
                {
                    if (!acyclic(add->base) || !acyclic(add->additive) || !acyclic(add->reference)) return false;
                }
                else if (auto *bs = dynamic_cast<BlendSpace1DNode *>(node.get()))
                {
                    for (const auto &pt : bs->points)
                        if (!acyclic(pt.node)) return false;
                }
                else if (auto *bs2 = dynamic_cast<BlendSpace2DNode *>(node.get()))
                {
                    for (const auto &pt : bs2->points)
                        if (!acyclic(pt.node)) return false;
                }
                else if (auto *sm = dynamic_cast<StateMachineNode *>(node.get()))
                {
                    for (const auto &st : sm->machine.states)
                        if (st.motion && !acyclic(st.motion)) return false;
                }
                visiting.erase(node.get());
                visited.insert(node.get());
                return true;
            };
            return acyclic(root) && root->validate(error);
        }

        AnimationStateMachine *findStateMachine(const std::shared_ptr<AnimationNode> &root, int max_depth)
        {
            std::function<AnimationStateMachine *(const std::shared_ptr<AnimationNode> &, int)> find =
                [&](const std::shared_ptr<AnimationNode> &node, int depth) -> AnimationStateMachine *
            {
                if (!node || depth > max_depth) return nullptr;
                if (auto *machine = dynamic_cast<StateMachineNode *>(node.get())) return &machine->machine;
                if (auto *blend = dynamic_cast<Blend2Node *>(node.get()))
                {
                    if (auto *found = find(blend->a, depth + 1)) return found;
                    return find(blend->b, depth + 1);
                }
                if (auto *add = dynamic_cast<Add2Node *>(node.get()))
                {
                    if (auto *found = find(add->base, depth + 1)) return found;
                    if (auto *found = find(add->additive, depth + 1)) return found;
                    return find(add->reference, depth + 1);
                }
                if (auto *bs1 = dynamic_cast<BlendSpace1DNode *>(node.get()))
                {
                    for (const auto &pt : bs1->points)
                        if (auto *found = find(pt.node, depth + 1)) return found;
                }
                if (auto *bs2 = dynamic_cast<BlendSpace2DNode *>(node.get()))
                {
                    for (const auto &pt : bs2->points)
                        if (auto *found = find(pt.node, depth + 1)) return found;
                }
                return nullptr;
            };
            return find(root, 0);
        }
    } // namespace Animation
} // namespace Genesis
