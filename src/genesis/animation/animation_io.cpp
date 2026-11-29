#include "animation/animation_io.hpp"

#include "external/json.hpp"

#include <filesystem>
#include <fstream>

namespace Genesis
{
    namespace Animation
    {
        namespace
        {
            using Json = nlohmann::json;

            Json valueToJson(const AnimationValue &value)
            {
                return std::visit([](const auto &v) -> Json {
                    using T = std::decay_t<decltype(v)>;
                    if constexpr (std::is_same_v<T, bool>) return {{"type", "bool"}, {"value", v}};
                    else if constexpr (std::is_same_v<T, int32_t>) return {{"type", "int"}, {"value", v}};
                    else if constexpr (std::is_same_v<T, float>) return {{"type", "float"}, {"value", v}};
                    else if constexpr (std::is_same_v<T, Math::Vec2>) return {{"type", "vec2"}, {"value", {v.x, v.y}}};
                    else if constexpr (std::is_same_v<T, Math::Vec3>) return {{"type", "vec3"}, {"value", {v.x, v.y, v.z}}};
                    else if constexpr (std::is_same_v<T, Math::Vec4>) return {{"type", "vec4"}, {"value", {v.x, v.y, v.z, v.w}}};
                    else if constexpr (std::is_same_v<T, Math::Quat>) return {{"type", "quat"}, {"value", {v.x, v.y, v.z, v.w}}};
                    else if constexpr (std::is_same_v<T, Math::Color>) return {{"type", "color"}, {"value", {v.r, v.g, v.b, v.a}}};
                    else return {{"type", "string"}, {"value", v}};
                }, value);
            }

            bool valueFromJson(const Json &json, AnimationValue &out, std::string *error)
            {
                try
                {
                    const std::string type = json.at("type").get<std::string>();
                    const auto &v = json.at("value");
                    if (type == "bool") out = v.get<bool>();
                    else if (type == "int") out = v.get<int32_t>();
                    else if (type == "float") out = v.get<float>();
                    else if (type == "vec2") out = Math::Vec2(v[0], v[1]);
                    else if (type == "vec3") out = Math::Vec3(v[0], v[1], v[2]);
                    else if (type == "vec4") out = Math::Vec4(v[0], v[1], v[2], v[3]);
                    else if (type == "quat") out = Math::Quat(v[0], v[1], v[2], v[3]);
                    else if (type == "color") out = Math::Color(v[0], v[1], v[2], v[3]);
                    else if (type == "string") out = v.get<std::string>();
                    else throw std::runtime_error("unknown animation value type: " + type);
                    return true;
                }
                catch (const std::exception &ex)
                {
                    if (error) *error = ex.what();
                    return false;
                }
            }

            Json keyToJson(const Keyframe &key)
            {
                return {{"time", key.time}, {"value", valueToJson(key.value)},
                        {"in_tangent", valueToJson(key.in_tangent)}, {"out_tangent", valueToJson(key.out_tangent)}};
            }

            bool keyFromJson(const Json &json, Keyframe &key, std::string *error)
            {
                try
                {
                    key.time = json.at("time");
                    return valueFromJson(json.at("value"), key.value, error) &&
                           valueFromJson(json.at("in_tangent"), key.in_tangent, error) &&
                           valueFromJson(json.at("out_tangent"), key.out_tangent, error);
                }
                catch (const std::exception &ex) { if (error) *error = ex.what(); return false; }
            }

            Json nodeToJson(const std::shared_ptr<AnimationNode> &node)
            {
                if (!node) return Json();
                if (auto clip = std::dynamic_pointer_cast<ClipNode>(node))
                    return {{"type", "clip"}, {"clip", clip->clip}, {"time", clip->time}, {"speed", clip->speed}};
                if (auto blend = std::dynamic_pointer_cast<Blend2Node>(node))
                    return {{"type", "blend2"}, {"weight", blend->weight}, {"a", nodeToJson(blend->a)}, {"b", nodeToJson(blend->b)}};
                if (auto add = std::dynamic_pointer_cast<Add2Node>(node))
                    return {{"type", "add2"}, {"weight", add->weight}, {"base", nodeToJson(add->base)},
                            {"additive", nodeToJson(add->additive)}, {"reference", nodeToJson(add->reference)}};
                if (auto bs = std::dynamic_pointer_cast<BlendSpace1DNode>(node))
                {
                    Json j = {{"type", "blend_space_1d"}, {"parameter", bs->parameter}, {"position", bs->position}};
                    j["points"] = Json::array();
                    for (const auto &pt : bs->points)
                        j["points"].push_back({{"pos", pt.pos}, {"node", nodeToJson(pt.node)}});
                    return j;
                }
                if (auto machine = std::dynamic_pointer_cast<StateMachineNode>(node))
                {
                    Json j = {{"type", "state_machine"}};
                    for (const auto &state : machine->machine.states)
                        j["states"].push_back({{"name", state.name}, {"clip", state.clip}, {"speed", state.speed}});
                    for (const auto &transition : machine->machine.transitions)
                        j["transitions"].push_back({{"from", transition.from}, {"to", transition.to},
                            {"mode", (uint32_t)transition.mode}, {"advance_mode", (uint32_t)transition.advance_mode},
                            {"duration", transition.duration}, {"priority", transition.priority},
                            {"reset", transition.reset}, {"condition", transition.condition}});
                    return j;
                }
                return Json();
            }

            std::shared_ptr<AnimationNode> nodeFromJson(const Json &json, std::string *error)
            {
                try
                {
                    const std::string type = json.at("type").get<std::string>();
                    if (type == "clip")
                    {
                        auto node = std::make_shared<ClipNode>();
                        node->clip = json.at("clip"); node->time = json.value("time", 0.0f); node->speed = json.value("speed", 1.0f);
                        return node;
                    }
                    if (type == "blend2")
                    {
                        auto node = std::make_shared<Blend2Node>();
                        node->weight = json.value("weight", 0.5f);
                        node->a = nodeFromJson(json.at("a"), error); node->b = nodeFromJson(json.at("b"), error);
                        return node;
                    }
                    if (type == "add2")
                    {
                        auto node = std::make_shared<Add2Node>();
                        node->weight = json.value("weight", 1.0f);
                        node->base = nodeFromJson(json.at("base"), error);
                        node->additive = nodeFromJson(json.at("additive"), error);
                        node->reference = nodeFromJson(json.at("reference"), error);
                        return node;
                    }
                    if (type == "blend_space_1d")
                    {
                        auto node = std::make_shared<BlendSpace1DNode>();
                        node->parameter = json.value("parameter", "");
                        node->position = json.value("position", 0.0f);
                        for (const auto &pt : json.value("points", Json::array()))
                            node->addPoint(pt.at("pos").get<float>(), nodeFromJson(pt.at("node"), error));
                        return node;
                    }
                    if (type == "state_machine")
                    {
                        auto node = std::make_shared<StateMachineNode>();
                        for (const auto &state : json.value("states", Json::array()))
                            node->machine.states.push_back({state.at("name"), state.at("clip"), state.value("speed", 1.0f)});
                        for (const auto &transition : json.value("transitions", Json::array()))
                            node->machine.transitions.push_back({transition.at("from"), transition.at("to"),
                                (TransitionMode)transition.value("mode", 0u), (AdvanceMode)transition.value("advance_mode", 2u),
                                transition.value("duration", 0.2f), transition.value("priority", 1),
                                transition.value("reset", true), transition.value("condition", "")});
                        return node;
                    }
                    throw std::runtime_error("unknown animation node type: " + type);
                }
                catch (const std::exception &ex) { if (error) *error = ex.what(); return nullptr; }
            }

            bool writeText(const std::string &path, const std::string &text, std::string *error)
            {
                try
                {
                    const std::filesystem::path file(path);
                    if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path());
                    std::ofstream stream(file, std::ios::binary | std::ios::trunc);
                    if (!stream) { if (error) *error = "cannot open " + path; return false; }
                    stream << text;
                    return stream.good();
                }
                catch (const std::exception &ex) { if (error) *error = ex.what(); return false; }
            }

            bool readText(const std::string &path, std::string &text, std::string *error)
            {
                std::ifstream stream(path, std::ios::binary);
                if (!stream) { if (error) *error = "cannot open " + path; return false; }
                text.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
                return true;
            }
        }

        std::string clipToJson(const AnimationClip &clip, int indent)
        {
            Json j = {{"version", 1}, {"kind", "Genesis.AnimationClip"}, {"name", clip.name},
                      {"duration", clip.duration}, {"loop_mode", (uint32_t)clip.loop_mode}};
            for (const auto &track : clip.tracks)
            {
                Json t = {{"node_index", track.node_index}, {"channel", (uint32_t)track.channel},
                          {"property", track.property}, {"interpolation", (uint32_t)track.interpolation}};
                for (const auto &key : track.keys) t["keys"].push_back(keyToJson(key));
                j["tracks"].push_back(t);
            }
            for (const auto &event : clip.events)
                j["events"].push_back({{"time", event.time}, {"name", event.name},
                                       {"value", valueToJson(event.value)}, {"node_index", event.node_index}});
            return j.dump(indent);
        }

        bool clipFromJson(const std::string &text, std::shared_ptr<AnimationClip> &out, std::string *error)
        {
            try
            {
                const Json j = Json::parse(text);
                if (j.value("version", 0) != 1 || j.value("kind", "") != "Genesis.AnimationClip")
                    throw std::runtime_error("expected Genesis.AnimationClip version 1");
                auto clip = std::make_shared<AnimationClip>();
                clip->name = j.at("name"); clip->duration = j.at("duration");
                const uint32_t loop = j.value("loop_mode", 0u);
                if (loop > 2) throw std::runtime_error("invalid loop mode");
                clip->loop_mode = (LoopMode)loop;
                for (const auto &track_json : j.value("tracks", Json::array()))
                {
                    AnimationTrack track;
                    track.node_index = track_json.at("node_index"); track.channel = (Channel)track_json.at("channel");
                    track.property = track_json.value("property", ""); track.interpolation = (Interpolation)track_json.value("interpolation", 1u);
                    if ((uint32_t)track.channel > (uint32_t)Channel::Method || (uint32_t)track.interpolation > 2)
                        throw std::runtime_error("invalid channel or interpolation");
                    for (const auto &key_json : track_json.value("keys", Json::array()))
                    {
                        Keyframe key;
                        if (!keyFromJson(key_json, key, error)) return false;
                        track.addKey(key);
                    }
                    clip->tracks.push_back(std::move(track));
                }
                for (const auto &event_json : j.value("events", Json::array()))
                {
                    AnimationEvent event;
                    event.time = event_json.at("time"); event.name = event_json.at("name"); event.node_index = event_json.value("node_index", -1);
                    if (!valueFromJson(event_json.at("value"), event.value, error)) return false;
                    clip->events.push_back(event);
                }
                if (!clip->validate(error)) return false;
                out = clip;
                return true;
            }
            catch (const std::exception &ex) { if (error) *error = ex.what(); return false; }
        }

        std::string treeToJson(const AnimationTree &tree, int indent)
        {
            return Json({{"version", 1}, {"kind", "Genesis.AnimationTree"}, {"active", tree.active}, {"root", nodeToJson(tree.root)}}).dump(indent);
        }

        bool treeFromJson(const std::string &text, AnimationTree &out, std::string *error)
        {
            try
            {
                const Json j = Json::parse(text);
                if (j.value("version", 0) != 1 || j.value("kind", "") != "Genesis.AnimationTree")
                    throw std::runtime_error("expected Genesis.AnimationTree version 1");
                std::shared_ptr<AnimationNode> root = nodeFromJson(j.at("root"), error);
                if (!root) return false;
                AnimationTree candidate;
                candidate.active = j.value("active", true);
                candidate.root = root;
                if (!candidate.validate(error)) return false;
                out.root = root;
                out.active = candidate.active;
                return true;
            }
            catch (const std::exception &ex) { if (error) *error = ex.what(); return false; }
        }

        bool saveClip(const std::string &path, const AnimationClip &clip, std::string *error) { return writeText(path, clipToJson(clip), error); }
        bool loadClip(const std::string &path, std::shared_ptr<AnimationClip> &out, std::string *error)
        { std::string text; return readText(path, text, error) && clipFromJson(text, out, error); }
        bool saveTree(const std::string &path, const AnimationTree &tree, std::string *error) { return writeText(path, treeToJson(tree), error); }
        bool loadTree(const std::string &path, AnimationTree &out, std::string *error)
        { std::string text; return readText(path, text, error) && treeFromJson(text, out, error); }
    } // namespace Animation
} // namespace Genesis
