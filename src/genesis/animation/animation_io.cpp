#include "animation/animation_io.hpp"

#include "external/json.hpp"
#include "resource/resource_types.hpp"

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
                {
                    Json j = {{"type", "blend2"}, {"weight", blend->weight},
                              {"a", nodeToJson(blend->a)}, {"b", nodeToJson(blend->b)}};
                    if (!blend->weight_parameter.empty()) j["weight_parameter"] = blend->weight_parameter;
                    if (blend->filter_enabled || !blend->bone_mask.empty())
                    {
                        j["filter_enabled"] = blend->filter_enabled;
                        j["bone_mask"] = blend->bone_mask;
                    }
                    return j;
                }
                if (auto add = std::dynamic_pointer_cast<Add2Node>(node))
                {
                    Json j = {{"type", "add2"}, {"weight", add->weight}, {"base", nodeToJson(add->base)},
                              {"additive", nodeToJson(add->additive)}, {"reference", nodeToJson(add->reference)}};
                    if (!add->weight_parameter.empty()) j["weight_parameter"] = add->weight_parameter;
                    if (add->filter_enabled || !add->bone_mask.empty())
                    {
                        j["filter_enabled"] = add->filter_enabled;
                        j["bone_mask"] = add->bone_mask;
                    }
                    return j;
                }
                if (auto bs = std::dynamic_pointer_cast<BlendSpace1DNode>(node))
                {
                    Json j = {{"type", "blend_space_1d"}, {"parameter", bs->parameter}, {"position", bs->position}};
                    j["points"] = Json::array();
                    for (const auto &pt : bs->points)
                        j["points"].push_back({{"pos", pt.pos}, {"node", nodeToJson(pt.node)}});
                    return j;
                }
                if (auto bs2 = std::dynamic_pointer_cast<BlendSpace2DNode>(node))
                {
                    Json j = {{"type", "blend_space_2d"},
                              {"parameter_x", bs2->parameter_x},
                              {"parameter_y", bs2->parameter_y},
                              {"position", {bs2->position.x, bs2->position.y}}};
                    j["points"] = Json::array();
                    for (const auto &pt : bs2->points)
                        j["points"].push_back({{"pos", {pt.pos.x, pt.pos.y}}, {"node", nodeToJson(pt.node)}});
                    return j;
                }
                if (auto machine = std::dynamic_pointer_cast<StateMachineNode>(node))
                {
                    Json j = {{"type", "state_machine"}, {"states", Json::array()}, {"transitions", Json::array()}};
                    for (const auto &state : machine->machine.states)
                    {
                        Json sj = {{"name", state.name}, {"clip", state.clip}, {"speed", state.speed}};
                        if (state.motion) sj["motion"] = nodeToJson(state.motion);
                        if (state.has_editor_pos) sj["editor_pos"] = {state.editor_pos.x, state.editor_pos.y};
                        j["states"].push_back(std::move(sj));
                    }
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
                        node->weight_parameter = json.value("weight_parameter", "");
                        node->filter_enabled = json.value("filter_enabled", false);
                        if (json.contains("bone_mask") && json["bone_mask"].is_array())
                        {
                            for (const auto &b : json["bone_mask"])
                                if (b.is_number_integer()) node->bone_mask.push_back(b.get<int32_t>());
                        }
                        node->a = nodeFromJson(json.at("a"), error); node->b = nodeFromJson(json.at("b"), error);
                        return node;
                    }
                    if (type == "add2")
                    {
                        auto node = std::make_shared<Add2Node>();
                        node->weight = json.value("weight", 1.0f);
                        node->weight_parameter = json.value("weight_parameter", "");
                        node->filter_enabled = json.value("filter_enabled", false);
                        if (json.contains("bone_mask") && json["bone_mask"].is_array())
                        {
                            for (const auto &b : json["bone_mask"])
                                if (b.is_number_integer()) node->bone_mask.push_back(b.get<int32_t>());
                        }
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
                    if (type == "blend_space_2d")
                    {
                        auto node = std::make_shared<BlendSpace2DNode>();
                        node->parameter_x = json.value("parameter_x", "");
                        node->parameter_y = json.value("parameter_y", "");
                        if (json.contains("position") && json["position"].is_array() && json["position"].size() >= 2)
                            node->position = Math::Vec2(json["position"][0].get<float>(), json["position"][1].get<float>());
                        for (const auto &pt : json.value("points", Json::array()))
                        {
                            const auto &pos = pt.at("pos");
                            if (!pos.is_array() || pos.size() < 2) throw std::runtime_error("blend_space_2d point pos requires [x, y]");
                            node->addPoint(Math::Vec2(pos[0].get<float>(), pos[1].get<float>()),
                                           nodeFromJson(pt.at("node"), error));
                        }
                        return node;
                    }
                    if (type == "state_machine")
                    {
                        auto node = std::make_shared<StateMachineNode>();
                        for (const auto &state : json.value("states", Json::array()))
                        {
                            AnimationState st;
                            st.name = state.at("name").get<std::string>();
                            st.clip = state.value("clip", std::string());
                            st.speed = state.value("speed", 1.0f);
                            if (state.contains("motion") && state["motion"].is_object())
                            {
                                st.motion = nodeFromJson(state["motion"], error);
                                if (!st.motion) return nullptr;
                            }
                            if (state.contains("editor_pos") && state["editor_pos"].is_array() && state["editor_pos"].size() >= 2)
                            {
                                st.editor_pos = Math::Vec2(state["editor_pos"][0].get<float>(), state["editor_pos"][1].get<float>());
                                st.has_editor_pos = true;
                            }
                            node->machine.states.push_back(std::move(st));
                        }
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
            Json j = {{"version", 1},
                      {"kind", "Genesis.AnimationTree"},
                      {"active", tree.active},
                      {"initial_state", tree.initial_state},
                      {"parameters", Json::object()},
                      {"bool_parameters", Json::object()},
                      {"clip_events", Json::object()},
                      {"root", nodeToJson(tree.root)}};
            for (const auto &kv : tree.parameters()) j["parameters"][kv.first] = kv.second;
            for (const auto &kv : tree.boolParameters()) j["bool_parameters"][kv.first] = kv.second;
            for (const auto &kv : tree.clipEvents())
            {
                Json arr = Json::array();
                for (const auto &ev : kv.second)
                    arr.push_back({{"time", ev.time}, {"name", ev.name},
                                   {"value", valueToJson(ev.value)}, {"node_index", ev.node_index}});
                j["clip_events"][kv.first] = std::move(arr);
            }
            return j.dump(indent);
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
                candidate.initial_state = j.value("initial_state", std::string());
                candidate.root = root;
                if (j.contains("parameters") && j["parameters"].is_object())
                {
                    for (auto it = j["parameters"].begin(); it != j["parameters"].end(); ++it)
                        if (it.value().is_number()) candidate.setParameter(it.key(), it.value().get<float>());
                }
                if (j.contains("bool_parameters") && j["bool_parameters"].is_object())
                {
                    for (auto it = j["bool_parameters"].begin(); it != j["bool_parameters"].end(); ++it)
                        if (it.value().is_boolean()) candidate.setBool(it.key(), it.value().get<bool>());
                }
                if (j.contains("clip_events") && j["clip_events"].is_object())
                {
                    for (auto it = j["clip_events"].begin(); it != j["clip_events"].end(); ++it)
                    {
                        if (!it.value().is_array()) continue;
                        std::vector<AnimationEvent> events;
                        for (const auto &evj : it.value())
                        {
                            AnimationEvent ev;
                            ev.time = evj.at("time").get<float>();
                            ev.name = evj.at("name").get<std::string>();
                            ev.node_index = evj.value("node_index", -1);
                            if (evj.contains("value") && evj["value"].is_object())
                            {
                                if (!valueFromJson(evj["value"], ev.value, error)) return false;
                            }
                            else if (evj.contains("value") && evj["value"].is_string())
                                ev.value = evj["value"].get<std::string>();
                            else if (evj.contains("value") && evj["value"].is_number())
                                ev.value = evj["value"].get<float>();
                            else if (evj.contains("value") && evj["value"].is_boolean())
                                ev.value = evj["value"].get<bool>();
                            events.push_back(std::move(ev));
                        }
                        candidate.setClipEvents(it.key(), std::move(events));
                    }
                }
                if (!candidate.validate(error)) return false;
                const AnimationLibrary *existing_lib = out.library();
                const std::string existing_asset = out.graph_asset;
                out = std::move(candidate);
                out.setLibrary(existing_lib);
                out.graph_asset = existing_asset;
                return true;
            }
            catch (const std::exception &ex) { if (error) *error = ex.what(); return false; }
        }

        bool saveClip(const std::string &path, const AnimationClip &clip, std::string *error) { return writeText(path, clipToJson(clip), error); }
        bool loadClip(const std::string &path, std::shared_ptr<AnimationClip> &out, std::string *error)
        { std::string text; return readText(path, text, error) && clipFromJson(text, out, error); }

        bool loadClipFromResource(const std::string &path, const std::string &asset_root,
                                  std::shared_ptr<AnimationClip> &out, std::string *error)
        {
            if (path.empty()) { if (error) *error = "empty animation clip path"; return false; }
            std::string text;
            const std::filesystem::path p(path);
            const std::string resolved = (p.is_absolute() || asset_root.empty())
                ? path : ResourceIO::joinPath(asset_root, path);
            if (!ResourceIO::readFileText(resolved, text) && !ResourceIO::readFileText(path, text))
            {
                if (error) *error = "cannot read animation clip: " + path;
                return false;
            }
            return clipFromJson(text, out, error);
        }

        bool saveTree(const std::string &path, const AnimationTree &tree, std::string *error) { return writeText(path, treeToJson(tree), error); }
        bool loadTree(const std::string &path, AnimationTree &out, std::string *error)
        { std::string text; return readText(path, text, error) && treeFromJson(text, out, error); }

        bool loadTreeFromResource(const std::string &path, const std::string &asset_root,
                                  AnimationTree &out, std::string *error)
        {
            if (path.empty())
            {
                if (error) *error = "empty animation graph path";
                return false;
            }
            std::string text;
            const std::filesystem::path p(path);
            const std::string resolved = (p.is_absolute() || asset_root.empty())
                ? path
                : ResourceIO::joinPath(asset_root, path);
            if (!ResourceIO::readFileText(resolved, text) && !ResourceIO::readFileText(path, text))
            {
                if (error) *error = "cannot read animation graph: " + path;
                return false;
            }
            if (!treeFromJson(text, out, error)) return false;
            return true;
        }
    } // namespace Animation
} // namespace Genesis
