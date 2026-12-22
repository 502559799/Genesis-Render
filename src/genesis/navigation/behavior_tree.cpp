/*
 * Genesis Render - Behavior Tree, Blackboard & .bt.json Persistence implementation (P4-3)
 */
#include "navigation/behavior_tree.hpp"

#include "animation/animation_components.hpp"
#include "ecs/components.hpp"
#include "external/json.hpp"
#include "navigation/nav_components.hpp"
#include "navigation/navigation_system.hpp"
#include "resource/resource_types.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <unordered_set>

namespace Genesis
{
    namespace Navigation
    {
        namespace
        {
            using Json = nlohmann::json;

            Json bbValueToJson(const BlackboardValue &val)
            {
                return std::visit([](const auto &v) -> Json {
                    using T = std::decay_t<decltype(v)>;
                    if constexpr (std::is_same_v<T, bool>) return {{"type", "bool"}, {"value", v}};
                    else if constexpr (std::is_same_v<T, int32_t>) return {{"type", "int"}, {"value", v}};
                    else if constexpr (std::is_same_v<T, float>) return {{"type", "float"}, {"value", v}};
                    else if constexpr (std::is_same_v<T, Math::Vec3>) return {{"type", "vec3"}, {"value", {v.x, v.y, v.z}}};
                    else return {{"type", "string"}, {"value", v}};
                }, val);
            }

            bool bbValueFromJson(const Json &j, BlackboardValue &out, std::string *error)
            {
                try
                {
                    if (j.is_boolean()) { out = j.get<bool>(); return true; }
                    if (j.is_number_integer()) { out = j.get<int32_t>(); return true; }
                    if (j.is_number()) { out = j.get<float>(); return true; }
                    if (j.is_string()) { out = j.get<std::string>(); return true; }
                    if (j.is_array() && j.size() == 3)
                    {
                        out = Math::Vec3(j[0].get<float>(), j[1].get<float>(), j[2].get<float>());
                        return true;
                    }
                    if (j.is_object() && j.contains("type") && j.contains("value"))
                    {
                        const std::string t = j["type"].get<std::string>();
                        const Json &v = j["value"];
                        if (t == "bool") out = v.get<bool>();
                        else if (t == "int") out = v.get<int32_t>();
                        else if (t == "float") out = v.get<float>();
                        else if (t == "vec3") out = Math::Vec3(v[0].get<float>(), v[1].get<float>(), v[2].get<float>());
                        else if (t == "string") out = v.get<std::string>();
                        else throw std::runtime_error("unknown blackboard value type: " + t);
                        return true;
                    }
                    throw std::runtime_error("invalid blackboard value JSON");
                }
                catch (const std::exception &ex)
                {
                    if (error) *error = ex.what();
                    return false;
                }
            }

            bool asNumeric(const BlackboardValue &val, float &out)
            {
                if (const auto *f = std::get_if<float>(&val)) { out = *f; return true; }
                if (const auto *i = std::get_if<int32_t>(&val)) { out = (float)*i; return true; }
                if (const auto *b = std::get_if<bool>(&val)) { out = *b ? 1.0f : 0.0f; return true; }
                return false;
            }

            bool compareBBValues(const BlackboardValue &lhs, const BlackboardValue &rhs, const std::string &op)
            {
                float lf = 0.0f, rf = 0.0f;
                if (asNumeric(lhs, lf) && asNumeric(rhs, rf))
                {
                    if (op == "==") return std::fabs(lf - rf) <= 1e-4f;
                    if (op == "!=") return std::fabs(lf - rf) > 1e-4f;
                    if (op == ">") return lf > rf;
                    if (op == ">=") return lf >= rf;
                    if (op == "<") return lf < rf;
                    if (op == "<=") return lf <= rf;
                    return false;
                }
                if (const auto *ls = std::get_if<std::string>(&lhs))
                {
                    if (const auto *rs = std::get_if<std::string>(&rhs))
                    {
                        if (op == "==") return *ls == *rs;
                        if (op == "!=") return *ls != *rs;
                    }
                }
                return false;
            }

            bool resolveGoalPosition(const BTNode &node, const BTTickContext &ctx, const Blackboard &bb, Math::Vec3 &out_pos)
            {
                if (!node.target_entity.empty() && ctx.world)
                {
                    ECS::Entity te = ctx.world->findEntity(node.target_entity);
                    if (te.valid())
                    {
                        if (const auto *tc = ctx.world->getComponent<ECS::TransformComponent>(te))
                        {
                            out_pos = tc->position;
                            return true;
                        }
                    }
                }
                if (!node.bb_key.empty())
                {
                    if (const BlackboardValue *v = bb.find(node.bb_key))
                    {
                        if (const auto *p = std::get_if<Math::Vec3>(v)) { out_pos = *p; return true; }
                        if (const auto *s = std::get_if<std::string>(v); s && !s->empty() && ctx.world)
                        {
                            ECS::Entity te = ctx.world->findEntity(*s);
                            if (te.valid())
                            {
                                if (const auto *tc = ctx.world->getComponent<ECS::TransformComponent>(te))
                                {
                                    out_pos = tc->position;
                                    return true;
                                }
                            }
                        }
                    }
                }
                out_pos = node.target_pos;
                return true;
            }

            Json nodeToJson(const std::shared_ptr<BTNode> &node)
            {
                if (!node) return Json();
                Json j = {
                    {"id", node->id},
                    {"type", btNodeTypeName(node->type)},
                    {"name", node->name}
                };
                if (!node->bb_key.empty()) j["bb_key"] = node->bb_key;
                if (node->type == BTNodeType::BBCheck) j["compare_op"] = node->compare_op;
                if (node->type == BTNodeType::BBCheck || node->type == BTNodeType::SetBB)
                    j["value"] = bbValueToJson(node->value);
                if (!node->target_entity.empty()) j["target_entity"] = node->target_entity;
                if (node->type == BTNodeType::MoveTo || node->type == BTNodeType::CheckTargetInRange)
                {
                    j["target_pos"] = {node->target_pos.x, node->target_pos.y, node->target_pos.z};
                    j["range"] = node->range;
                }
                if (node->type == BTNodeType::Wait || node->type == BTNodeType::Cooldown || node->type == BTNodeType::Timeout)
                    j["duration"] = node->duration;
                if (node->type == BTNodeType::Repeater) j["repeat_count"] = node->repeat_count;
                if (node->type == BTNodeType::Parallel) j["require_all"] = node->parallel_require_all;
                if (node->type == BTNodeType::Patrol)
                {
                    Json wps = Json::array();
                    for (const Math::Vec3 &w : node->waypoints) wps.push_back({w.x, w.y, w.z});
                    j["waypoints"] = std::move(wps);
                    j["patrol_loop"] = node->patrol_loop;
                }
                if (node->type == BTNodeType::AnimTrigger || node->type == BTNodeType::AnimSetFloat ||
                    node->type == BTNodeType::AnimSetBool || node->type == BTNodeType::LuaCallback)
                {
                    j["param_name"] = node->param_name;
                    if (node->type == BTNodeType::AnimSetFloat) j["param_float"] = node->param_float;
                    if (node->type == BTNodeType::AnimSetBool) j["param_bool"] = node->param_bool;
                }
                if (node->has_editor_pos) j["editor_pos"] = {node->editor_pos.x, node->editor_pos.y};
                if (!node->children.empty())
                {
                    Json ch = Json::array();
                    for (const auto &c : node->children) ch.push_back(nodeToJson(c));
                    j["children"] = std::move(ch);
                }
                return j;
            }

            std::shared_ptr<BTNode> nodeFromJson(const Json &j, std::string *error, int depth = 0)
            {
                if (depth > 32)
                {
                    if (error) *error = "behavior tree exceeds maximum nesting depth (32)";
                    return nullptr;
                }
                try
                {
                    if (!j.is_object()) throw std::runtime_error("behavior tree node must be an object");
                    auto node = std::make_shared<BTNode>();
                    node->id = j.value("id", 0u);
                    const std::string tname = j.at("type").get<std::string>();
                    if (!parseBTNodeType(tname, node->type))
                        throw std::runtime_error("unknown behavior tree node type: " + tname);
                    node->name = j.value("name", tname);
                    node->bb_key = j.value("bb_key", std::string());
                    node->compare_op = j.value("compare_op", std::string("=="));
                    if (j.contains("value") && !bbValueFromJson(j["value"], node->value, error))
                        return nullptr;
                    node->target_entity = j.value("target_entity", std::string());
                    if (j.contains("target_pos") && j["target_pos"].is_array() && j["target_pos"].size() >= 3)
                        node->target_pos = Math::Vec3(j["target_pos"][0].get<float>(),
                                                      j["target_pos"][1].get<float>(),
                                                      j["target_pos"][2].get<float>());
                    node->range = j.value("range", 4.0f);
                    node->duration = j.value("duration", 1.0f);
                    node->repeat_count = j.value("repeat_count", 0);
                    node->parallel_require_all = j.value("require_all", false);
                    if (j.contains("waypoints") && j["waypoints"].is_array())
                    {
                        for (const auto &wp : j["waypoints"])
                            if (wp.is_array() && wp.size() >= 3)
                                node->waypoints.emplace_back(wp[0].get<float>(), wp[1].get<float>(), wp[2].get<float>());
                    }
                    node->patrol_loop = j.value("patrol_loop", true);
                    node->param_name = j.value("param_name", std::string());
                    node->param_float = j.value("param_float", 0.0f);
                    node->param_bool = j.value("param_bool", false);
                    if (j.contains("editor_pos") && j["editor_pos"].is_array() && j["editor_pos"].size() >= 2)
                    {
                        node->editor_pos = Math::Vec2(j["editor_pos"][0].get<float>(), j["editor_pos"][1].get<float>());
                        node->has_editor_pos = true;
                    }
                    if (j.contains("children") && j["children"].is_array())
                    {
                        for (const auto &cj : j["children"])
                        {
                            auto child = nodeFromJson(cj, error, depth + 1);
                            if (!child) return nullptr;
                            node->children.push_back(std::move(child));
                        }
                    }
                    return node;
                }
                catch (const std::exception &ex)
                {
                    if (error) *error = ex.what();
                    return nullptr;
                }
            }
        } // namespace

        const char *btStatusName(BTStatus s)
        {
            switch (s)
            {
                case BTStatus::Idle: return "Idle";
                case BTStatus::Running: return "Running";
                case BTStatus::Success: return "Success";
                case BTStatus::Failure: return "Failure";
            }
            return "Idle";
        }

        const char *btNodeTypeName(BTNodeType type)
        {
            switch (type)
            {
                case BTNodeType::Sequence: return "sequence";
                case BTNodeType::Selector: return "selector";
                case BTNodeType::Parallel: return "parallel";
                case BTNodeType::Inverter: return "inverter";
                case BTNodeType::Repeater: return "repeater";
                case BTNodeType::Cooldown: return "cooldown";
                case BTNodeType::Timeout: return "timeout";
                case BTNodeType::Succeeder: return "succeeder";
                case BTNodeType::BBCheck: return "bb_check";
                case BTNodeType::CheckTargetInRange: return "check_target_in_range";
                case BTNodeType::CheckArrived: return "check_arrived";
                case BTNodeType::Wait: return "wait";
                case BTNodeType::MoveTo: return "move_to";
                case BTNodeType::Patrol: return "patrol";
                case BTNodeType::SetBB: return "set_bb";
                case BTNodeType::AnimTrigger: return "anim_trigger";
                case BTNodeType::AnimSetFloat: return "anim_set_float";
                case BTNodeType::AnimSetBool: return "anim_set_bool";
                case BTNodeType::LuaCallback: return "lua_callback";
            }
            return "sequence";
        }

        bool parseBTNodeType(const std::string &name, BTNodeType &out)
        {
            static const std::unordered_map<std::string, BTNodeType> kMap = {
                {"sequence", BTNodeType::Sequence},
                {"selector", BTNodeType::Selector},
                {"parallel", BTNodeType::Parallel},
                {"inverter", BTNodeType::Inverter},
                {"repeater", BTNodeType::Repeater},
                {"cooldown", BTNodeType::Cooldown},
                {"timeout", BTNodeType::Timeout},
                {"succeeder", BTNodeType::Succeeder},
                {"bb_check", BTNodeType::BBCheck},
                {"check_target_in_range", BTNodeType::CheckTargetInRange},
                {"check_arrived", BTNodeType::CheckArrived},
                {"wait", BTNodeType::Wait},
                {"move_to", BTNodeType::MoveTo},
                {"patrol", BTNodeType::Patrol},
                {"set_bb", BTNodeType::SetBB},
                {"anim_trigger", BTNodeType::AnimTrigger},
                {"anim_set_float", BTNodeType::AnimSetFloat},
                {"anim_set_bool", BTNodeType::AnimSetBool},
                {"lua_callback", BTNodeType::LuaCallback}
            };
            auto it = kMap.find(name);
            if (it == kMap.end()) return false;
            out = it->second;
            return true;
        }

        bool Blackboard::getBool(const std::string &key, bool fallback) const
        {
            const BlackboardValue *v = find(key);
            if (!v) return fallback;
            if (const auto *b = std::get_if<bool>(v)) return *b;
            if (const auto *i = std::get_if<int32_t>(v)) return *i != 0;
            if (const auto *f = std::get_if<float>(v)) return std::fabs(*f) > 1e-6f;
            return fallback;
        }

        int32_t Blackboard::getInt(const std::string &key, int32_t fallback) const
        {
            const BlackboardValue *v = find(key);
            if (!v) return fallback;
            if (const auto *i = std::get_if<int32_t>(v)) return *i;
            if (const auto *f = std::get_if<float>(v)) return (int32_t)*f;
            if (const auto *b = std::get_if<bool>(v)) return *b ? 1 : 0;
            return fallback;
        }

        float Blackboard::getFloat(const std::string &key, float fallback) const
        {
            const BlackboardValue *v = find(key);
            if (!v) return fallback;
            if (const auto *f = std::get_if<float>(v)) return *f;
            if (const auto *i = std::get_if<int32_t>(v)) return (float)*i;
            if (const auto *b = std::get_if<bool>(v)) return *b ? 1.0f : 0.0f;
            return fallback;
        }

        Math::Vec3 Blackboard::getVec3(const std::string &key, const Math::Vec3 &fallback) const
        {
            const BlackboardValue *v = find(key);
            if (v)
                if (const auto *p = std::get_if<Math::Vec3>(v)) return *p;
            return fallback;
        }

        std::string Blackboard::getString(const std::string &key, const std::string &fallback) const
        {
            const BlackboardValue *v = find(key);
            if (v)
                if (const auto *s = std::get_if<std::string>(v)) return *s;
            return fallback;
        }

        void BehaviorTree::assignMissingIds()
        {
            uint32_t next_id = 1;
            std::function<void(const std::shared_ptr<BTNode> &)> scanMax = [&](const std::shared_ptr<BTNode> &n) {
                if (!n) return;
                next_id = std::max(next_id, n->id + 1);
                for (const auto &c : n->children) scanMax(c);
            };
            scanMax(root);
            std::function<void(const std::shared_ptr<BTNode> &)> fill = [&](const std::shared_ptr<BTNode> &n) {
                if (!n) return;
                if (n->id == 0) n->id = next_id++;
                for (const auto &c : n->children) fill(c);
            };
            fill(root);
        }

        void BehaviorTree::resetNode(BTNode &node, bool reset_cooldown)
        {
            node.last_status = BTStatus::Idle;
            node.timer = 0.0f;
            if (reset_cooldown) node.cooldown_remaining = 0.0f;
            node.counter = 0;
            node.active_child = 0;
            for (const auto &c : node.children)
                if (c) resetNode(*c, reset_cooldown);
        }

        void BehaviorTree::reset()
        {
            active_leaf_name_.clear();
            active_leaf_id_ = 0;
            if (root) resetNode(*root, true);
        }

        bool BehaviorTree::validate(std::string *error) const
        {
            if (!root) { if (error) *error = "BehaviorTree has no root node"; return false; }
            std::unordered_set<const BTNode *> visiting, visited;
            std::function<bool(const std::shared_ptr<BTNode> &)> check = [&](const std::shared_ptr<BTNode> &n) -> bool {
                if (!n) { if (error) *error = "BehaviorTree contains null child node"; return false; }
                if (visited.count(n.get())) return true;
                if (visiting.count(n.get())) { if (error) *error = "BehaviorTree contains a cycle"; return false; }
                visiting.insert(n.get());
                for (const auto &c : n->children)
                    if (!check(c)) return false;
                visiting.erase(n.get());
                visited.insert(n.get());
                return true;
            };
            return check(root);
        }

        BTStatus BehaviorTree::tick(BTTickContext &ctx)
        {
            if (!root) return BTStatus::Failure;
            // Tick down cooldown timers across the whole tree even for branches not entered this tick.
            std::function<void(BTNode &)> decCooldowns = [&](BTNode &n) {
                if (n.cooldown_remaining > 0.0f && ctx.dt > 0.0f)
                    n.cooldown_remaining = std::max(0.0f, n.cooldown_remaining - ctx.dt);
                for (const auto &c : n.children)
                    if (c) decCooldowns(*c);
            };
            decCooldowns(*root);
            return tickNode(*root, ctx);
        }

        BTStatus BehaviorTree::tickNode(BTNode &node, BTTickContext &ctx)
        {
            node.last_tick_frame = ctx.frame;
            auto finish = [&](BTStatus st, bool is_leaf = false) -> BTStatus {
                node.last_status = st;
                if (is_leaf && (st == BTStatus::Running || st == BTStatus::Success))
                {
                    active_leaf_name_ = node.name.empty() ? btNodeTypeName(node.type) : node.name;
                    active_leaf_id_ = node.id;
                }
                return st;
            };

            switch (node.type)
            {
                case BTNodeType::Sequence:
                {
                    if (node.children.empty()) return finish(BTStatus::Success);
                    size_t i = node.active_child < node.children.size() ? node.active_child : 0;
                    for (; i < node.children.size(); ++i)
                    {
                        if (!node.children[i]) continue;
                        const BTStatus st = tickNode(*node.children[i], ctx);
                        if (st == BTStatus::Running)
                        {
                            node.active_child = i;
                            return finish(BTStatus::Running);
                        }
                        if (st == BTStatus::Failure)
                        {
                            node.active_child = 0;
                            return finish(BTStatus::Failure);
                        }
                    }
                    node.active_child = 0;
                    return finish(BTStatus::Success);
                }
                case BTNodeType::Selector:
                {
                    if (node.children.empty()) return finish(BTStatus::Failure);
                    for (size_t i = 0; i < node.children.size(); ++i)
                    {
                        if (!node.children[i]) continue;
                        const BTStatus st = tickNode(*node.children[i], ctx);
                        if (st == BTStatus::Running || st == BTStatus::Success)
                        {
                            // Reset lower-priority branches if a higher-priority branch preempted them.
                            for (size_t j = i + 1; j < node.children.size(); ++j)
                                if (node.children[j] && node.children[j]->last_status == BTStatus::Running)
                                    resetNode(*node.children[j], false);
                            node.active_child = i;
                            return finish(st);
                        }
                    }
                    node.active_child = 0;
                    return finish(BTStatus::Failure);
                }
                case BTNodeType::Parallel:
                {
                    if (node.children.empty()) return finish(BTStatus::Success);
                    size_t succ = 0, fail = 0;
                    for (const auto &c : node.children)
                    {
                        if (!c) continue;
                        const BTStatus st = tickNode(*c, ctx);
                        if (st == BTStatus::Success) ++succ;
                        else if (st == BTStatus::Failure) ++fail;
                    }
                    if (node.parallel_require_all)
                    {
                        if (fail > 0) return finish(BTStatus::Failure);
                        if (succ == node.children.size()) return finish(BTStatus::Success);
                        return finish(BTStatus::Running);
                    }
                    if (succ > 0) return finish(BTStatus::Success);
                    if (fail == node.children.size()) return finish(BTStatus::Failure);
                    return finish(BTStatus::Running);
                }
                case BTNodeType::Inverter:
                {
                    if (node.children.empty() || !node.children[0]) return finish(BTStatus::Failure);
                    const BTStatus st = tickNode(*node.children[0], ctx);
                    if (st == BTStatus::Success) return finish(BTStatus::Failure);
                    if (st == BTStatus::Failure) return finish(BTStatus::Success);
                    return finish(st);
                }
                case BTNodeType::Succeeder:
                {
                    if (!node.children.empty() && node.children[0])
                    {
                        const BTStatus st = tickNode(*node.children[0], ctx);
                        if (st == BTStatus::Running) return finish(BTStatus::Running);
                    }
                    return finish(BTStatus::Success);
                }
                case BTNodeType::Repeater:
                {
                    if (node.children.empty() || !node.children[0]) return finish(BTStatus::Success);
                    const BTStatus st = tickNode(*node.children[0], ctx);
                    if (st == BTStatus::Running) return finish(BTStatus::Running);
                    if (node.repeat_count <= 0) return finish(BTStatus::Running);
                    ++node.counter;
                    if (node.counter >= node.repeat_count)
                    {
                        node.counter = 0;
                        return finish(BTStatus::Success);
                    }
                    return finish(BTStatus::Running);
                }
                case BTNodeType::Cooldown:
                {
                    if (node.children.empty() || !node.children[0]) return finish(BTStatus::Failure);
                    if (node.cooldown_remaining > 0.0f && node.last_status != BTStatus::Running)
                        return finish(BTStatus::Failure);
                    const BTStatus st = tickNode(*node.children[0], ctx);
                    if (st != BTStatus::Running)
                        node.cooldown_remaining = std::max(0.0f, node.duration);
                    return finish(st);
                }
                case BTNodeType::Timeout:
                {
                    if (node.children.empty() || !node.children[0]) return finish(BTStatus::Failure);
                    if (node.last_status != BTStatus::Running) node.timer = 0.0f;
                    node.timer += ctx.dt;
                    if (node.timer >= std::max(0.01f, node.duration))
                    {
                        resetNode(*node.children[0], false);
                        node.timer = 0.0f;
                        return finish(BTStatus::Failure);
                    }
                    const BTStatus st = tickNode(*node.children[0], ctx);
                    if (st != BTStatus::Running) node.timer = 0.0f;
                    return finish(st);
                }
                case BTNodeType::BBCheck:
                {
                    if (node.compare_op == "exists")
                        return finish(blackboard.has(node.bb_key) ? BTStatus::Success : BTStatus::Failure, true);
                    if (node.compare_op == "not_exists")
                        return finish(!blackboard.has(node.bb_key) ? BTStatus::Success : BTStatus::Failure, true);
                    const BlackboardValue *lhs = blackboard.find(node.bb_key);
                    if (!lhs) return finish(BTStatus::Failure, true);
                    return finish(compareBBValues(*lhs, node.value, node.compare_op) ? BTStatus::Success : BTStatus::Failure, true);
                }
                case BTNodeType::CheckTargetInRange:
                {
                    if (!ctx.world || !ctx.entity.valid()) return finish(BTStatus::Failure, true);
                    const auto *self_tc = ctx.world->getComponent<ECS::TransformComponent>(ctx.entity);
                    if (!self_tc) return finish(BTStatus::Failure, true);
                    Math::Vec3 goal(0.0f);
                    if (!resolveGoalPosition(node, ctx, blackboard, goal)) return finish(BTStatus::Failure, true);
                    const float d = std::hypot(goal.x - self_tc->position.x, goal.z - self_tc->position.z);
                    return finish(d <= node.range ? BTStatus::Success : BTStatus::Failure, true);
                }
                case BTNodeType::CheckArrived:
                {
                    if (!ctx.world || !ctx.entity.valid()) return finish(BTStatus::Failure, true);
                    const auto *agent = ctx.world->getComponent<ECS::NavAgentComponent>(ctx.entity);
                    return finish((agent && agent->arrived) ? BTStatus::Success : BTStatus::Failure, true);
                }
                case BTNodeType::Wait:
                {
                    if (node.last_status != BTStatus::Running) node.timer = 0.0f;
                    node.timer += ctx.dt;
                    if (node.timer >= std::max(0.0f, node.duration))
                    {
                        node.timer = 0.0f;
                        return finish(BTStatus::Success, true);
                    }
                    return finish(BTStatus::Running, true);
                }
                case BTNodeType::MoveTo:
                {
                    if (!ctx.world || !ctx.entity.valid()) return finish(BTStatus::Failure, true);
                    auto *agent = ctx.world->getComponent<ECS::NavAgentComponent>(ctx.entity);
                    const auto *tc = ctx.world->getComponent<ECS::TransformComponent>(ctx.entity);
                    if (!agent || !tc) return finish(BTStatus::Failure, true);
                    Math::Vec3 goal(0.0f);
                    resolveGoalPosition(node, ctx, blackboard, goal);
                    const float accept = node.range > 0.05f ? node.range : agent->stopping_distance;
                    const float dist = std::hypot(goal.x - tc->position.x, goal.z - tc->position.z);
                    if (dist <= accept)
                    {
                        agent->has_target = false;
                        agent->arrived = true;
                        agent->path_status = ECS::NavPathStatus::Arrived;
                        return finish(BTStatus::Success, true);
                    }
                    const float target_shift = std::hypot(goal.x - agent->target.x, goal.z - agent->target.z);
                    if (!agent->has_target || target_shift > 0.25f)
                    {
                        if (ctx.navigation) ctx.navigation->setAgentTarget(*ctx.world, ctx.entity, goal);
                        else
                        {
                            agent->target = goal;
                            agent->has_target = true;
                            agent->arrived = false;
                            agent->repath_requested = true;
                        }
                    }
                    if (agent->path_status == ECS::NavPathStatus::Blocked)
                        return finish(BTStatus::Failure, true);
                    return finish(BTStatus::Running, true);
                }
                case BTNodeType::Patrol:
                {
                    if (node.waypoints.empty() || !ctx.world || !ctx.entity.valid())
                        return finish(BTStatus::Failure, true);
                    auto *agent = ctx.world->getComponent<ECS::NavAgentComponent>(ctx.entity);
                    const auto *tc = ctx.world->getComponent<ECS::TransformComponent>(ctx.entity);
                    if (!agent || !tc) return finish(BTStatus::Failure, true);
                    if (node.counter < 0 || (size_t)node.counter >= node.waypoints.size())
                        node.counter = 0;
                    const Math::Vec3 wp = node.waypoints[(size_t)node.counter];
                    const float accept = std::max(0.35f, agent->stopping_distance);
                    const float dist = std::hypot(wp.x - tc->position.x, wp.z - tc->position.z);
                    if (dist <= accept)
                    {
                        ++node.counter;
                        if ((size_t)node.counter >= node.waypoints.size())
                            node.counter = node.patrol_loop ? 0 : (int32_t)node.waypoints.size() - 1;
                        blackboard.setInt("patrol_index", node.counter);
                        agent->has_target = false;
                        agent->arrived = true;
                        agent->path_status = ECS::NavPathStatus::Arrived;
                        return finish(BTStatus::Success, true);
                    }
                    const float shift = std::hypot(wp.x - agent->target.x, wp.z - agent->target.z);
                    if (!agent->has_target || shift > 0.2f)
                    {
                        if (ctx.navigation) ctx.navigation->setAgentTarget(*ctx.world, ctx.entity, wp);
                        else
                        {
                            agent->target = wp;
                            agent->has_target = true;
                            agent->arrived = false;
                            agent->repath_requested = true;
                        }
                    }
                    return finish(BTStatus::Running, true);
                }
                case BTNodeType::SetBB:
                {
                    if (!node.bb_key.empty()) blackboard.set(node.bb_key, node.value);
                    return finish(BTStatus::Success, true);
                }
                case BTNodeType::AnimTrigger:
                {
                    if (ctx.world && ctx.entity.valid() && !node.param_name.empty())
                        if (auto *at = ctx.world->getComponent<ECS::AnimationTreeComponent>(ctx.entity))
                            at->tree.trigger(node.param_name);
                    return finish(BTStatus::Success, true);
                }
                case BTNodeType::AnimSetFloat:
                {
                    if (ctx.world && ctx.entity.valid() && !node.param_name.empty())
                        if (auto *at = ctx.world->getComponent<ECS::AnimationTreeComponent>(ctx.entity))
                            at->tree.setParameter(node.param_name, node.param_float);
                    return finish(BTStatus::Success, true);
                }
                case BTNodeType::AnimSetBool:
                {
                    if (ctx.world && ctx.entity.valid() && !node.param_name.empty())
                        if (auto *at = ctx.world->getComponent<ECS::AnimationTreeComponent>(ctx.entity))
                            at->tree.setBool(node.param_name, node.param_bool);
                    return finish(BTStatus::Success, true);
                }
                case BTNodeType::LuaCallback:
                {
                    if (ctx.custom_callback && !node.param_name.empty())
                        return finish(ctx.custom_callback(ctx.entity, node.param_name, blackboard), true);
                    return finish(BTStatus::Failure, true);
                }
            }
            return finish(BTStatus::Failure);
        }

        std::string btToJson(const BehaviorTree &tree, int indent)
        {
            Json j = {
                {"version", 1},
                {"kind", "Genesis.BehaviorTree"},
                {"name", tree.name},
                {"blackboard", Json::object()},
                {"root", nodeToJson(tree.root)}
            };
            for (const auto &kv : tree.blackboard.values())
                j["blackboard"][kv.first] = bbValueToJson(kv.second);
            return j.dump(indent);
        }

        bool btFromJson(const std::string &text, BehaviorTree &out, std::string *error)
        {
            try
            {
                const Json j = Json::parse(text);
                if (j.value("version", 0) != 1 || j.value("kind", "") != "Genesis.BehaviorTree")
                    throw std::runtime_error("expected Genesis.BehaviorTree version 1");
                auto root = nodeFromJson(j.at("root"), error, 0);
                if (!root) return false;
                BehaviorTree cand;
                cand.name = j.value("name", std::string("BehaviorTree"));
                cand.root = std::move(root);
                if (j.contains("blackboard") && j["blackboard"].is_object())
                {
                    for (auto it = j["blackboard"].begin(); it != j["blackboard"].end(); ++it)
                    {
                        BlackboardValue val;
                        if (!bbValueFromJson(it.value(), val, error)) return false;
                        cand.blackboard.set(it.key(), val);
                    }
                }
                if (!cand.validate(error)) return false;
                cand.assignMissingIds();
                out = std::move(cand);
                return true;
            }
            catch (const std::exception &ex)
            {
                if (error) *error = ex.what();
                return false;
            }
        }

        bool saveBehaviorTree(const std::string &path, const BehaviorTree &tree, std::string *error)
        {
            try
            {
                const std::filesystem::path f(path);
                if (f.has_parent_path()) std::filesystem::create_directories(f.parent_path());
                std::ofstream ofs(f, std::ios::binary | std::ios::trunc);
                if (!ofs) { if (error) *error = "cannot open " + path; return false; }
                ofs << btToJson(tree, 2) << "\n";
                return ofs.good();
            }
            catch (const std::exception &ex)
            {
                if (error) *error = ex.what();
                return false;
            }
        }

        bool loadBehaviorTreeFromResource(const std::string &path, const std::string &asset_root,
                                          BehaviorTree &out, std::string *error)
        {
            if (path.empty()) { if (error) *error = "empty behavior tree path"; return false; }
            std::string text;
            const std::filesystem::path p(path);
            const std::string resolved = (p.is_absolute() || asset_root.empty())
                ? path
                : ResourceIO::joinPath(asset_root, path);
            if (!ResourceIO::readFileText(resolved, text) && !ResourceIO::readFileText(path, text))
            {
                if (error) *error = "cannot read behavior tree: " + path;
                return false;
            }
            return btFromJson(text, out, error);
        }
    } // namespace Navigation
} // namespace Genesis
