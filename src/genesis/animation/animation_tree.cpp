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
            if (tree.library())
                if (auto clip_resource = tree.library()->find(clip)) pose = clip_resource->sample(time, false);
            if (std::isfinite(dt) && std::isfinite(speed)) time += dt * speed;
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
            return blendPoses(left, right, Math::saturate(weight));
        }

        bool Blend2Node::validate(std::string *error) const
        {
            if (!a || !b) { if (error) *error = "Blend2Node has a missing input"; return false; }
            return a->validate(error) && b->validate(error);
        }

        AnimationPose Add2Node::evaluate(AnimationTree &tree, float dt)
        {
            if (!base || !additive || !reference) return AnimationPose();
            AnimationPose b = base->evaluate(tree, dt), a = additive->evaluate(tree, dt), r = reference->evaluate(tree, 0.0f);
            return additiveBlend(b, a, r, weight);
        }

        bool Add2Node::validate(std::string *error) const
        {
            if (!base || !additive || !reference) { if (error) *error = "Add2Node has a missing input"; return false; }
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
                    return blendPoses(pose_a, pose_b, t);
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

        const AnimationState *AnimationStateMachine::findState(const std::string &name) const
        {
            for (const AnimationState &state : states) if (state.name == name) return &state;
            return nullptr;
        }

        bool AnimationStateMachine::start(const std::string &state, const AnimationLibrary &library)
        {
            const AnimationState *entry = findState(state);
            if (!entry || !library.find(entry->clip)) return false;
            current_ = state;
            previous_.clear();
            route_.clear();
            state_time_ = previous_time_ = fade_time_ = fade_duration_ = 0.0f;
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
            if (!state || !library.find(state->clip)) return false;
            previous_ = current_;
            previous_time_ = state_time_;
            current_ = target;
            state_time_ = (transition.mode == TransitionMode::Sync || !transition.reset) ? previous_time_ : 0.0f;
            fade_duration_ = std::max(0.0f, transition.duration);
            fade_time_ = 0.0f;
            if (fade_duration_ <= 0.0f) previous_.clear();
            if (!transition.condition.empty()) triggers_.erase(transition.condition);
            return true;
        }

        AnimationPose AnimationStateMachine::evaluate(const AnimationLibrary &library, float dt)
        {
            if (current_.empty() && !states.empty()) start(states.front().name, library);
            const AnimationState *current = findState(current_);
            if (!current) return AnimationPose();
            auto current_clip = library.find(current->clip);
            if (!current_clip) return AnimationPose();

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
                    if (current_clip->loop_mode != LoopMode::None) break;
                    const float remaining = current_clip->duration - current_clip->resolveTime(state_time_);
                    if (remaining > selected->duration) break;
                }
                const std::string destination = selected->to;
                if (!beginTransition(destination, *selected, library)) break;
                if (from_route && !route_.empty()) route_.erase(route_.begin());
                current = findState(current_);
                if (!current) break;
                current_clip = library.find(current->clip);
                if (!current_clip) break;
                if (!previous_.empty()) break;
            }

            AnimationPose pose = current_clip ? current_clip->sample(state_time_, false) : AnimationPose();
            if (!previous_.empty())
            {
                const AnimationState *previous = findState(previous_);
                if (previous)
                {
                    auto previous_clip = library.find(previous->clip);
                    if (previous_clip)
                    {
                        AnimationPose old_pose = previous_clip->sample(previous_time_, false);
                        pose = blendPoses(old_pose, pose, transitionWeight());
                    }
                }
            }
            const float old_state_time = state_time_;
            state_time_ += dt * current->speed;
            if (current_clip) current_clip->collectEvents(old_state_time, state_time_, pose.events);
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
                if (states[i].name.empty() || states[i].clip.empty() || !std::isfinite(states[i].speed))
                { if (error) *error = "state requires a name, clip and finite speed"; return false; }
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
            return tree.library() ? machine.evaluate(*tree.library(), dt) : AnimationPose();
        }

        bool StateMachineNode::validate(std::string *error) const { return machine.validate(error); }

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
                visiting.erase(node.get());
                visited.insert(node.get());
                return true;
            };
            return acyclic(root) && root->validate(error);
        }
    } // namespace Animation
} // namespace Genesis
