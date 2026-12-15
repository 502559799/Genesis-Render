#include "editor/core/editor_commands.hpp"

#include <charconv>
#include <cmath>
#include <memory>
#include <random>
#include <set>
#include <unordered_map>

namespace Genesis::Editor
{
    namespace
    {
        using Json = nlohmann::json;
        using Entity = ECS::Entity;
        using Index = std::unordered_map<uint64_t, Entity>;

        uint64_t parseUid(const Json &value)
        {
            if (!value.is_string()) return 0;
            const auto &s = value.get_ref<const std::string &>();
            if (s.empty() || s.front() == '0') return 0;
            uint64_t id = 0;
            const auto r = std::from_chars(s.data(), s.data() + s.size(), id);
            return r.ec == std::errc{} && r.ptr == s.data() + s.size() ? id : 0;
        }

        bool matches(const Json &rule, const Json &value)
        {
            const auto &type = rule.at("type");
            if (type == "boolean") return value.is_boolean();
            if (type == "string")
            {
                if (!value.is_string()) return false;
                const auto &s = value.get_ref<const std::string &>();
                return s.size() >= rule.value("minLength", 0u) && s.size() <= rule.at("maxBytes").get<size_t>()
                    && s.find('\0') == std::string::npos;
            }
            if (type == "array")
            {
                if (!value.is_array() || value.size() != rule.at("minItems").get<size_t>()) return false;
                for (const auto &v : value) if (!matches(rule.at("items"), v)) return false;
                return true;
            }
            if (type == "integer" && !value.is_number_integer()) return false;
            if (!value.is_number()) return false;
            const double n = value.get<double>();
            return std::isfinite(n) && n >= rule.at("minimum").get<double>() && n <= rule.at("maximum").get<double>();
        }

        struct Change
        {
            uint64_t uid;
            const EditorProperty *property;
            Json before, after;
        };
        using Changes = std::vector<Change>;

        std::string stage(Engine &engine, Entity e, const std::string &path, const Json &value,
                          bool remote, Changes &changes)
        {
            const auto &world = engine.world();
            const auto *p = findEditorProperty(engine, e, path);
            if (!p || (remote && p->schema.value("readOnly", false))) return "unsupported_property";
            if (remote && metaOf(world, e)->locked) return "locked";
            if (!matches(p->schema, value)) return "invalid_value";
            if (path == "transform.rotation")
            {
                double norm = 0;
                for (double v : value) norm += v * v;
                if (std::abs(norm - 1) > 1e-5) return "expected_unit_quaternion";
            }
            if (path == "node.name")
            {
                if (value == "__EditorMotionDriver") return "reserved_name";
                auto other = world.findEntity(value.get<std::string>());
                if (other.valid() && other != e) return "duplicate_name";
            }
            auto before = p->read(world, e);
            // Match ECS float precision, even if the client sends a double.
            auto after = value;
            if (after.is_array())
                for (auto &v : after) v = v.get<float>();
            else if (p->schema.at("type") == "number") after = after.get<float>();
            if (before != after) changes.push_back({uidOf(world, e), p, std::move(before), std::move(after)});
            return {};
        }

        // Store only touched fields. Structural undo can recreate the same UID
        // with a different ECS handle. Resolve again before replaying any write.
        template <class Resolve>
        void commit(Engine &engine, UndoRedoManager &history, Changes changes, Resolve resolve,
                    const std::string &label, const std::string &gesture = {})
        {
            if (changes.empty()) return;
            auto edits = std::make_shared<const Changes>(std::move(changes));
            auto replay = [&engine, edits](bool forward) {
                auto &w = engine.world();
                Index ids;
                if (edits->size() > 1)
                    for (auto e : w.entities())
                        if (isAuthoredNode(w, e)) ids.emplace(uidOf(w, e), e);
                std::vector<Entity> targets;
                targets.reserve(edits->size());
                for (const auto &edit : *edits)
                {
                    auto e = edits->size() == 1 ? findEntityByUid(w, edit.uid) :
                             ids.count(edit.uid) ? ids.at(edit.uid) : ECS::nullEntity();
                    if (!findEditorProperty(engine, e, edit.property->path)) return false;
                    targets.push_back(e);
                }
                size_t i = 0;
                for (const auto &edit : *edits)
                    edit.property->write(w, targets[i++], forward ? edit.after : edit.before);
                return true;
            };
            history.pushChecked(label, [replay] { return replay(false); }, [replay] { return replay(true); }, gesture);
            // Staging and commit run synchronously. Reuse the validated handles
            // on the hot path so an Inspector drag doesn't walk the scene.
            for (const auto &edit : *edits)
                edit.property->write(engine.world(), resolve(edit.uid), edit.after);
        }

        Json uidList(const SelectionManager &selection)
        {
            auto out = Json::array();
            for (auto uid : selection.uids()) out.push_back(std::to_string(uid));
            return out;
        }
    }

    bool editProperty(Engine &engine, UndoRedoManager &history, Entity entity, const std::string &path,
                      const Json &value, bool gesture)
    {
        Changes changes;
        if (!stage(engine, entity, path, value, false, changes).empty()) return false;
        const auto key = gesture ? std::to_string(uidOf(engine.world(), entity)) + "/" + path : "";
        commit(engine, history, std::move(changes), [entity](uint64_t) { return entity; }, "Edit " + path, key);
        return true;
    }

    EditorCommands::EditorCommands(Engine &engine, SelectionManager &selection, UndoRedoManager &history)
        : engine_(engine), selection_(selection), history_(history)
    {
        std::random_device random;
        session_ = std::to_string(random()) + "-" + std::to_string(random());
    }

    void EditorCommands::observeSelection()
    {
        if (last_selection_ == selection_.uids()) return;
        last_selection_ = selection_.uids();
        ++selection_generation_;
    }

    std::string EditorCommands::version() const
    {
        return session_ + "/" + std::to_string(history_.generation()) + "/" + std::to_string(selection_generation_);
    }

    Json EditorCommands::execute(const Json &req, const std::string &scene, bool busy, const Save &save)
    {
        observeSelection();
        auto failure = [](const std::string &error) -> Json { return {{"ok", false}, {"error", error}}; };
        if (busy) return failure("editor_busy");
        if (!req.is_object() || !req.contains("op") || !req["op"].is_string()) return failure("bad_request");
        const auto op = req["op"].get<std::string>();
        const bool read = op == "snapshot" || op == "inspect";
        if (!read && (!req.contains("version") || req["version"] != version())) return failure("version_conflict");
        for (auto it = req.begin(); it != req.end(); ++it)
        {
            if (it.key() == "op" || (!read && it.key() == "version") ||
                ((op == "inspect" || op == "select") && it.key() == "uids") ||
                (op == "apply" && it.key() == "edits")) continue;
            return failure("unexpected_argument");
        }

        Json out = {{"ok", true}};
        auto &world = engine_.world();
        Index ids;
        if (read || op == "select" || op == "apply")
        {
            for (auto e : world.entities())
            {
                if (!isAuthoredNode(world, e)) continue;
                const auto uid = uidOf(world, e);
                if (!uid || !ids.emplace(uid, e).second) return failure("ambiguous_uid");
            }
        }
        if (op == "snapshot")
        {
            out["scene"] = scene;
            auto &nodes = out["nodes"] = Json::array();
            for (auto e : world.entities())
            {
                if (!isAuthoredNode(world, e)) continue;
                const auto &m = *metaOf(world, e);
                nodes.push_back({{"uid", std::to_string(m.uid)}, {"parent", std::to_string(uidOf(world, world.parentOf(e)))},
                                 {"name", world.entityName(e)}, {"kind", nodeKindName(m.kind)},
                                 {"visible", m.visible}, {"locked", m.locked}});
            }
        }
        else if (op == "inspect" || op == "select")
        {
            if (op == "select" && !req.contains("uids")) return failure("missing_uids");
            const auto uids = req.contains("uids") ? req.at("uids") : uidList(selection_);
            if (!uids.is_array() || uids.size() > 256) return failure("invalid_uids");
            std::vector<uint64_t> selected;
            std::set<uint64_t> seen;
            if (op == "inspect") out["objects"] = Json::array();
            for (const auto &id : uids)
            {
                auto uid = parseUid(id);
                if (!ids.count(uid) || !seen.insert(uid).second) return failure("invalid_uid");
                selected.push_back(uid);
                if (op == "select") continue;
                auto e = ids.at(uid);
                Json obj = {{"uid", id}, {"components", Json::array()}};
                for (const auto &d : allComponentDescriptors())
                    if (d.has(engine_, e)) obj["components"].push_back(d.id);
                for (const auto &p : editorProperties())
                {
                    if (!findEditorProperty(engine_, e, p.path)) continue;
                    obj["properties"][p.path] = p.read(world, e);
                    out["schema"][p.path] = p.schema;
                }
                out["objects"].push_back(std::move(obj));
            }
            if (op == "select") selection_.setUids(selected);
        }
        else if (op == "apply")
        {
            if (!req.contains("edits") || !req["edits"].is_array() || req["edits"].empty() ||
                req["edits"].size() > 256) return failure("invalid_edits");
            Changes changes;
            std::set<std::pair<uint64_t, std::string>> seen;
            std::set<std::string> names;
            size_t index = 0;
            for (const auto &edit : req["edits"])
            {
                if (edit.size() != 3 || !edit.contains("uid") || !edit.contains("path") ||
                    !edit["path"].is_string() || !edit.contains("value")) return failure("invalid_edit");
                const auto uid = parseUid(edit["uid"]);
                const auto path = edit["path"].get<std::string>();
                std::string error;
                if (!ids.count(uid)) error = "invalid_uid";
                else if (!seen.emplace(uid, path).second) error = "duplicate_edit";
                else error = stage(engine_, ids.at(uid), path, edit["value"], true, changes);
                if (error.empty() && path == "node.name" && !names.insert(edit["value"].get<std::string>()).second)
                    error = "duplicate_name";
                if (!error.empty())
                {
                    auto result = failure(error);
                    result["index"] = index;
                    return result;
                }
                ++index;
            }
            out["changed"] = changes.size();
            const auto label = "MCP: edit " + std::to_string(changes.size()) + " properties";
            commit(engine_, history_, std::move(changes), [&](uint64_t uid) { return ids.at(uid); }, label);
        }
        else if (op == "undo")
        {
            if (!history_.canUndo()) return failure("nothing_to_undo");
            if (!history_.undo()) return failure("history_target_changed");
        }
        else if (op == "redo")
        {
            if (!history_.canRedo()) return failure("nothing_to_redo");
            if (!history_.redo()) return failure("history_target_changed");
        }
        else if (op == "save")
        {
            if (scene.empty() || !save) return failure("save_as_required");
            const auto error = save();
            if (!error.empty()) return failure(error);
        }
        else return failure("unknown_command");

        if (op == "undo" || op == "redo") selection_.pruneDead(world);
        observeSelection();
        out["version"] = version();
        out["selection"] = uidList(selection_);
        out["dirty"] = history_.isDirty();
        out["undo"] = history_.undoLabel();
        out["redo"] = history_.redoLabel();
        return out;
    }
}
