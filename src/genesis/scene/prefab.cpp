#include "scene/prefab.hpp"
#include "engine/engine.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "resource/resource_types.hpp"
#include "scene/scene_loader.hpp"
#include "scene/ui_layout_json.hpp"
#include "scene/world_2d_json.hpp"
#include "scene/terrain_json.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <unordered_map>
#include <unordered_set>

namespace Genesis::Scene
{
    using Json = nlohmann::json;

    namespace
    {
        constexpr int kMaxPrefabDepth = 16;

        std::string normalizeSlashes(std::string p)
        {
            std::replace(p.begin(), p.end(), '\\', '/');
            if (p.rfind("res://", 0) == 0) p = p.substr(6);
            return p;
        }

        std::string resolvePrefabFile(const Engine &engine, const std::string &path, const std::string &asset_root)
        {
            const std::string clean = normalizeSlashes(path);
            if (clean.empty()) return {};
            if (ResourceIO::fileExists(clean)) return clean;
            if (!asset_root.empty())
            {
                const std::string p = ResourceIO::joinPath(asset_root, clean);
                if (ResourceIO::fileExists(p)) return p;
            }
            if (!engine.packageRoot().empty())
            {
                const std::string p = ResourceIO::joinPath(engine.packageRoot(), clean);
                if (ResourceIO::fileExists(p)) return p;
            }
            if (!engine.config().asset_dir.empty())
            {
                const std::string p = ResourceIO::joinPath(engine.config().asset_dir, clean);
                if (ResourceIO::fileExists(p)) return p;
            }
            return !asset_root.empty() ? ResourceIO::joinPath(asset_root, clean) : clean;
        }

        std::string makeRelativePrefabPath(const std::string &path, const std::string &asset_root)
        {
            std::string p = normalizeSlashes(path);
            if (asset_root.empty()) return p;
            std::error_code ec;
            auto rel = std::filesystem::relative(std::filesystem::path(p), std::filesystem::path(asset_root), ec);
            if (!ec && !rel.empty())
            {
                std::string s = rel.generic_string();
                if (s.rfind("..", 0) != 0) return s;
            }
            return p;
        }

        bool jsonEqual(const Json &a, const Json &b)
        {
            if (a.is_number() && b.is_number())
                return std::abs(a.get<double>() - b.get<double>()) <= 1e-4;
            if (a.type() != b.type()) return false;
            if (a.is_array())
            {
                if (a.size() != b.size()) return false;
                for (size_t i = 0; i < a.size(); ++i)
                    if (!jsonEqual(a[i], b[i])) return false;
                return true;
            }
            if (a.is_object())
            {
                if (a.size() != b.size()) return false;
                for (auto it = a.begin(); it != a.end(); ++it)
                {
                    if (!b.contains(it.key()) || !jsonEqual(it.value(), b.at(it.key()))) return false;
                }
                return true;
            }
            return a == b;
        }

        void applyMemberOverride(Json &entity_json, const Json &override_obj)
        {
            if (!override_obj.is_object()) return;
            for (auto it = override_obj.begin(); it != override_obj.end(); ++it)
            {
                const std::string &key = it.key();
                if (key == "name" || key == "parent") continue;
                if (key == "transform" || key == "mesh" || key == "material" || key == "components" || key == "prefab")
                {
                    if (!entity_json.contains(key)) entity_json[key] = it.value();
                    else mergeJsonPatch(entity_json[key], it.value());
                }
                else
                {
                    // Shorthand component override (e.g. {"ui_widget": {"text": "Play"}}).
                    if (!entity_json.contains("components") || !entity_json["components"].is_object())
                        entity_json["components"] = Json::object();
                    if (!entity_json["components"].contains(key))
                        entity_json["components"][key] = it.value();
                    else
                        mergeJsonPatch(entity_json["components"][key], it.value());
                }
            }
        }

        // Fills schema defaults on template entities so diffing against live serialized entities
        // never produces spurious overrides for omitted default fields.
        Json normalizeTemplateEntity(Json ej)
        {
            if (!ej.contains("transform") || !ej["transform"].is_object())
                ej["transform"] = Json::object();
            auto &tr = ej["transform"];
            if (!tr.contains("position")) tr["position"] = {0.0f, 0.0f, 0.0f};
            if (!tr.contains("rotation")) tr["rotation"] = {0.0f, 0.0f, 0.0f, 1.0f};
            if (!tr.contains("scale")) tr["scale"] = {1.0f, 1.0f, 1.0f};

            if (ej.contains("components") && ej["components"].is_object())
            {
                auto &c = ej["components"];
                try
                {
                    if (c.contains("ui_layout")) c["ui_layout"] = c["ui_layout"].get<ECS::UILayoutComponent>();
                    if (c.contains("ui_widget")) c["ui_widget"] = c["ui_widget"].get<ECS::UIWidgetComponent>();
                    if (c.contains("terrain3d")) c["terrain3d"] = c["terrain3d"].get<ECS::Terrain3DComponent>();
                    if (c.contains("tilemap")) c["tilemap"] = c["tilemap"].get<ECS::TileMapComponent>();
                    if (c.contains("camera2d")) c["camera2d"] = c["camera2d"].get<ECS::Camera2DComponent>();
                    if (c.contains("physics2d")) c["physics2d"] = c["physics2d"].get<ECS::Body2DComponent>();
                }
                catch (...)
                {
                }
            }
            return ej;
        }

        std::vector<std::string> computeTemplateLocalPaths(const Json &entities)
        {
            const size_t n = entities.size();
            std::vector<std::string> paths(n);
            if (n == 0) return paths;
            std::unordered_map<std::string, size_t> name_to_idx;
            for (size_t i = 0; i < n; ++i)
            {
                const std::string name = entities[i].value("name", "Node_" + std::to_string(i));
                name_to_idx.emplace(name, i);
            }
            for (size_t i = 1; i < n; ++i)
            {
                std::vector<std::string> parts;
                size_t cur = i;
                std::unordered_set<size_t> seen;
                while (cur > 0 && seen.insert(cur).second)
                {
                    parts.push_back(entities[cur].value("name", "Node_" + std::to_string(cur)));
                    const std::string parent = entities[cur].value("parent", std::string());
                    auto it = name_to_idx.find(parent);
                    if (it == name_to_idx.end() || it->second == 0) break;
                    cur = it->second;
                }
                std::reverse(parts.begin(), parts.end());
                std::string joined;
                for (size_t k = 0; k < parts.size(); ++k)
                {
                    if (k) joined += '/';
                    joined += parts[k];
                }
                paths[i] = joined;
            }
            return paths;
        }

        std::string makeUniqueWorldName(const ECS::World &world, const std::string &base,
                                        const std::unordered_set<std::string> &reserved)
        {
            const std::string clean = base.empty() ? "Prefab" : base;
            if (!world.findEntity(clean).valid() && !reserved.count(clean)) return clean;
            for (int n = 2;; ++n)
            {
                std::string candidate = clean + "_" + std::to_string(n);
                if (!world.findEntity(candidate).valid() && !reserved.count(candidate)) return candidate;
            }
        }

        std::string leafNameOf(const std::string &name)
        {
            const size_t slash = name.rfind('/');
            return slash == std::string::npos ? name : name.substr(slash + 1);
        }
    } // namespace

    void mergeJsonPatch(Json &base, const Json &patch)
    {
        if (base.is_object() && patch.is_object())
        {
            for (auto it = patch.begin(); it != patch.end(); ++it)
            {
                if (base.contains(it.key()) && base[it.key()].is_object() && it.value().is_object())
                    mergeJsonPatch(base[it.key()], it.value());
                else
                    base[it.key()] = it.value();
            }
        }
        else
        {
            base = patch;
        }
    }

    Json diffJsonPatch(const Json &base, const Json &live)
    {
        if (jsonEqual(base, live)) return Json();
        if (!base.is_object() || !live.is_object()) return live;
        Json out = Json::object();
        for (auto it = live.begin(); it != live.end(); ++it)
        {
            if (!base.contains(it.key()))
            {
                out[it.key()] = it.value();
            }
            else
            {
                Json d = diffJsonPatch(base.at(it.key()), it.value());
                if (!d.is_null()) out[it.key()] = std::move(d);
            }
        }
        return out.empty() ? Json() : out;
    }

    bool isOwnedByActivePrefab(const ECS::World &world, ECS::Entity entity)
    {
        const auto *member = world.getComponent<ECS::PrefabMemberComponent>(entity);
        if (!member || member->owner_root == ECS::kInvalidEntityId) return false;
        const ECS::Entity owner = world.entityFromId(member->owner_root);
        if (!owner.valid()) return false;
        const auto *inst = world.getComponent<ECS::PrefabInstanceComponent>(owner);
        return inst && !inst->source.empty();
    }

    ECS::Entity findPrefabMember(const ECS::World &world, ECS::Entity root, const std::string &local_path)
    {
        if (!root.valid() || !world.isAlive(root)) return ECS::nullEntity();
        if (local_path.empty()) return root;
        if (const auto *pool = world.pool<ECS::PrefabMemberComponent>())
        {
            const auto &ids = pool->entities();
            const auto &comps = pool->components();
            for (size_t i = 0; i < comps.size(); ++i)
            {
                if (comps[i].owner_root == root.id && comps[i].local_path == local_path)
                    return world.entityFromId(ids[i]);
            }
        }
        // Fallback: walk hierarchy by leaf name when root was unpacked or hand-built.
        ECS::Entity cur = root;
        size_t pos = 0;
        while (pos < local_path.size() && cur.valid())
        {
            const size_t slash = local_path.find('/', pos);
            const std::string seg = slash == std::string::npos ? local_path.substr(pos) : local_path.substr(pos, slash - pos);
            ECS::Entity next = ECS::nullEntity();
            for (ECS::Entity ch : world.childrenOf(cur))
            {
                if (world.entityName(ch) == seg || leafNameOf(world.entityName(ch)) == seg)
                {
                    next = ch;
                    break;
                }
            }
            cur = next;
            if (slash == std::string::npos) break;
            pos = slash + 1;
        }
        return cur;
    }

    Json serializePrefabToJson(Engine &engine, ECS::Entity root, const std::string &asset_root,
                               const std::string &prefab_name)
    {
        ECS::World &world = engine.world();
        if (!root.valid() || !world.isAlive(root)) return Json();

        std::vector<ECS::Entity> collected;
        std::function<void(ECS::Entity, bool)> collect = [&](ECS::Entity e, bool is_root) {
            collected.push_back(e);
            // If a descendant is itself a linked PrefabInstance, keep it as a nested prefab link
            // and do not inline its owned members into the outer prefab.
            const bool nested_prefab = !is_root && world.hasComponent<ECS::PrefabInstanceComponent>(e) &&
                                       !world.getComponent<ECS::PrefabInstanceComponent>(e)->source.empty();
            for (ECS::Entity ch : world.childrenOf(e))
            {
                if (nested_prefab)
                {
                    const auto *m = world.getComponent<ECS::PrefabMemberComponent>(ch);
                    if (m && m->owner_root == e.id) continue;
                }
                collect(ch, false);
            }
        };
        collect(root, true);

        std::unordered_map<ECS::EntityId, std::string> clean_names;
        std::unordered_set<std::string> used_names;
        for (size_t i = 0; i < collected.size(); ++i)
        {
            ECS::Entity e = collected[i];
            std::string base = leafNameOf(world.entityName(e));
            if (i == 0 && !prefab_name.empty()) base = prefab_name;
            if (i > 0)
            {
                if (const auto *m = world.getComponent<ECS::PrefabMemberComponent>(e);
                    m && m->owner_root == root.id && !m->local_path.empty())
                    base = leafNameOf(m->local_path);
            }
            if (base.empty()) base = "Node_" + std::to_string(i);
            std::string unique = base;
            for (int n = 2; !used_names.insert(unique).second; ++n)
                unique = base + "_" + std::to_string(n);
            clean_names[e.id] = unique;
        }

        std::unordered_map<int32_t, std::string> exported_mats;
        Json mats = exportMaterialsForEntities(engine, collected, asset_root, exported_mats, false);

        Json ents = Json::array();
        for (size_t i = 0; i < collected.size(); ++i)
        {
            ECS::Entity e = collected[i];
            std::string parent_name;
            if (i > 0)
            {
                ECS::Entity p = world.parentOf(e);
                auto it = clean_names.find(p.id);
                if (it != clean_names.end()) parent_name = it->second;
            }
            Json ej = serializeEntityToJson(engine, e, asset_root, exported_mats, i == 0, &parent_name);
            ej["name"] = clean_names[e.id];
            ents.push_back(std::move(ej));
        }

        Json doc;
        doc["prefab_version"] = 1;
        doc["name"] = prefab_name.empty() ? clean_names[root.id] : prefab_name;
        if (!mats.empty()) doc["materials"] = std::move(mats);
        doc["entities"] = std::move(ents);
        return doc;
    }

    std::string serializePrefabToText(Engine &engine, ECS::Entity root, const std::string &asset_root,
                                      const std::string &prefab_name, int indent)
    {
        const Json doc = serializePrefabToJson(engine, root, asset_root, prefab_name);
        return doc.is_object() ? doc.dump(indent) + "\n" : std::string{};
    }

    bool savePrefabToFile(Engine &engine, ECS::Entity root, const std::string &prefab_path,
                          const std::string &asset_root, const std::string &prefab_name, std::string *error)
    {
        const std::string content = serializePrefabToText(engine, root, asset_root, prefab_name, 2);
        if (content.empty())
        {
            if (error) *error = "invalid prefab root entity";
            return false;
        }
        std::error_code ec;
        const std::filesystem::path p(prefab_path);
        if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
        std::ofstream out(prefab_path, std::ios::binary | std::ios::trunc);
        if (!out.is_open())
        {
            if (error) *error = "cannot open prefab file for writing: " + prefab_path;
            return false;
        }
        out.write(content.data(), (std::streamsize)content.size());
        out.close();
        if (!out.good())
        {
            if (error) *error = "failed writing prefab file: " + prefab_path;
            return false;
        }
        GEN_LOG_INFO("[Prefab] saved '%s' (%zu bytes)", prefab_path.c_str(), content.size());
        return true;
    }

    PrefabResult instantiatePrefabFromText(Engine &engine, const std::string &json_text,
                                           const std::string &source_rel_path, const std::string &asset_root,
                                           ECS::Entity parent, const std::string &instance_name,
                                           const Json &overrides, int depth, std::vector<std::string> *active_stack)
    {
        PrefabResult res;
        if (depth >= kMaxPrefabDepth)
        {
            res.error = "prefab nesting exceeds maximum depth (16)";
            return res;
        }
        const std::string norm_source = normalizeSlashes(source_rel_path);
        std::vector<std::string> local_stack;
        std::vector<std::string> &stack = active_stack ? *active_stack : local_stack;
        if (!norm_source.empty() && std::find(stack.begin(), stack.end(), norm_source) != stack.end())
        {
            res.error = "cyclic prefab reference detected: " + norm_source;
            return res;
        }

        Json doc;
        try
        {
            doc = Json::parse(json_text);
        }
        catch (const std::exception &ex)
        {
            res.error = std::string("prefab JSON parse error (") + norm_source + "): " + ex.what();
            return res;
        }
        if (!doc.is_object() || doc.value("prefab_version", 0) != 1 ||
            !doc.contains("entities") || !doc["entities"].is_array() || doc["entities"].empty())
        {
            res.error = "invalid prefab schema (expected prefab_version=1 and non-empty entities): " + norm_source;
            return res;
        }

        ECS::World &world = engine.world();
        Json &ents = doc["entities"];
        const auto local_paths = computeTemplateLocalPaths(ents);

        // Build collision-free world names for this instance while preserving hierarchy links.
        std::unordered_set<std::string> reserved;
        std::unordered_map<std::string, std::string> template_to_world;
        const std::string tpl_root_name = ents[0].value("name", doc.value("name", std::string("Prefab")));
        const std::string root_world_name = makeUniqueWorldName(
            world, instance_name.empty() ? tpl_root_name : instance_name, reserved);
        reserved.insert(root_world_name);
        template_to_world[tpl_root_name] = root_world_name;

        std::vector<std::string> world_names(ents.size());
        world_names[0] = root_world_name;
        for (size_t i = 1; i < ents.size(); ++i)
        {
            const std::string tpl_name = ents[i].value("name", "Node_" + std::to_string(i));
            const std::string candidate = root_world_name + "/" + local_paths[i];
            const std::string wname = makeUniqueWorldName(world, candidate, reserved);
            reserved.insert(wname);
            template_to_world[tpl_name] = wname;
            world_names[i] = wname;
        }

        for (size_t i = 0; i < ents.size(); ++i)
        {
            Json &ej = ents[i];
            ej["name"] = world_names[i];
            if (i == 0)
            {
                ej.erase("parent");
            }
            else
            {
                const std::string tpl_parent = ej.value("parent", tpl_root_name);
                auto it = template_to_world.find(tpl_parent);
                ej["parent"] = (it != template_to_world.end()) ? it->second : root_world_name;
            }
            if (overrides.is_object() && overrides.contains(local_paths[i]))
                applyMemberOverride(ej, overrides.at(local_paths[i]));
        }

        stack.push_back(norm_source);
        std::vector<ECS::Entity> spawned;
        const LoadResult lr = loadEntitiesFromDocument(engine, doc, asset_root, norm_source.empty() ? "prefab" : norm_source,
                                                       &spawned, depth, &stack);
        stack.pop_back();

        if (!lr.ok || spawned.empty() || !spawned[0].valid())
        {
            for (ECS::Entity e : spawned)
                if (world.isAlive(e)) world.destroyEntity(e);
            res.error = lr.error.empty() ? ("failed spawning prefab: " + norm_source) : lr.error;
            return res;
        }

        res.root = spawned[0];
        if (parent.valid() && world.isAlive(parent)) world.setParent(res.root, parent);

        auto &pi = world.addComponent<ECS::PrefabInstanceComponent>(res.root);
        pi.source = norm_source;
        pi.overrides = overrides.is_object() ? overrides : Json::object();

        for (size_t i = 1; i < spawned.size() && i < local_paths.size(); ++i)
        {
            if (!world.isAlive(spawned[i])) continue;
            auto &pm = world.addComponent<ECS::PrefabMemberComponent>(spawned[i]);
            pm.owner_root = res.root.id;
            pm.local_path = local_paths[i];
        }

        // Collect full spawned subtree (including any nested prefab grandchildren).
        std::function<void(ECS::Entity)> gatherAll = [&](ECS::Entity e) {
            res.entities.push_back(e);
            for (ECS::Entity ch : world.childrenOf(e)) gatherAll(ch);
        };
        gatherAll(res.root);
        res.ok = true;
        return res;
    }

    PrefabResult instantiatePrefabFromFile(Engine &engine, const std::string &prefab_path,
                                           const std::string &asset_root, ECS::Entity parent,
                                           const std::string &instance_name, const Json &overrides,
                                           int depth, std::vector<std::string> *active_stack)
    {
        PrefabResult res;
        const std::string resolved = resolvePrefabFile(engine, prefab_path, asset_root);
        std::string text;
        if (resolved.empty() || !ResourceIO::readFileText(resolved, text))
        {
            res.error = "cannot read prefab file: " + prefab_path;
            return res;
        }
        const std::string rel = makeRelativePrefabPath(resolved, asset_root);
        return instantiatePrefabFromText(engine, text, rel, asset_root, parent, instance_name,
                                         overrides, depth, active_stack);
    }

    Json computePrefabOverrides(Engine &engine, ECS::Entity root, const std::string &asset_root)
    {
        ECS::World &world = engine.world();
        const auto *pi = world.getComponent<ECS::PrefabInstanceComponent>(root);
        if (!pi || pi->source.empty()) return Json::object();

        const std::string resolved = resolvePrefabFile(engine, pi->source, asset_root);
        std::string text;
        if (resolved.empty() || !ResourceIO::readFileText(resolved, text))
            return pi->overrides.is_object() ? pi->overrides : Json::object();

        Json tpl = Json::parse(text, nullptr, false);
        if (tpl.is_discarded() || !tpl.contains("entities") || !tpl["entities"].is_array() || tpl["entities"].empty())
            return pi->overrides.is_object() ? pi->overrides : Json::object();

        const auto paths = computeTemplateLocalPaths(tpl["entities"]);
        std::vector<ECS::Entity> live_entities;
        std::unordered_map<std::string, ECS::Entity> live_by_path;
        live_by_path[""] = root;
        live_entities.push_back(root);
        for (size_t i = 1; i < paths.size(); ++i)
        {
            ECS::Entity m = findPrefabMember(world, root, paths[i]);
            if (m.valid())
            {
                live_by_path[paths[i]] = m;
                live_entities.push_back(m);
            }
        }

        std::unordered_map<int32_t, std::string> exported_mats;
        (void)exportMaterialsForEntities(engine, live_entities, asset_root, exported_mats, false);

        Json overrides = Json::object();
        for (size_t i = 0; i < tpl["entities"].size(); ++i)
        {
            const std::string &lp = paths[i];
            auto it = live_by_path.find(lp);
            if (it == live_by_path.end()) continue;
            Json base = normalizeTemplateEntity(tpl["entities"][i]);
            base.erase("name");
            base.erase("parent");

            const std::string empty_parent;
            Json live = serializeEntityToJson(engine, it->second, asset_root, exported_mats, i == 0, &empty_parent);
            live.erase("name");
            live.erase("parent");

            Json diff = diffJsonPatch(base, live);
            if (diff.is_object() && !diff.empty()) overrides[lp] = std::move(diff);
        }
        return overrides;
    }

    namespace
    {
        bool rebuildPrefabInstance(Engine &engine, ECS::Entity &root, const std::string &asset_root,
                                   const Json &overrides, std::string *error)
        {
            ECS::World &world = engine.world();
            const auto *pi = world.getComponent<ECS::PrefabInstanceComponent>(root);
            if (!pi || pi->source.empty())
            {
                if (error) *error = "entity is not a linked Prefab instance";
                return false;
            }
            const std::string source = pi->source;
            const std::string old_name = world.entityName(root);
            const ECS::Entity old_parent = world.parentOf(root);

            // Preserve any extra user-added children not owned by this prefab.
            std::vector<ECS::Entity> custom_children;
            for (ECS::Entity ch : world.childrenOf(root))
            {
                const auto *pm = world.getComponent<ECS::PrefabMemberComponent>(ch);
                if (!pm || pm->owner_root != root.id) custom_children.push_back(ch);
            }
            for (ECS::Entity ch : custom_children) world.setParent(ch, ECS::nullEntity());

            // Validate the prefab before destroying the existing instance.
            const std::string resolved = resolvePrefabFile(engine, source, asset_root);
            std::string text;
            if (resolved.empty() || !ResourceIO::readFileText(resolved, text))
            {
                for (ECS::Entity ch : custom_children) world.setParent(ch, root);
                if (error) *error = "cannot read prefab source: " + source;
                return false;
            }

            world.destroyEntity(root);
            PrefabResult pr = instantiatePrefabFromText(engine, text, source, asset_root, old_parent, old_name, overrides);
            if (!pr.ok || !pr.root.valid())
            {
                if (error) *error = pr.error;
                return false;
            }
            for (ECS::Entity ch : custom_children)
                if (world.isAlive(ch)) world.setParent(ch, pr.root);
            root = pr.root;
            return true;
        }
    } // namespace

    bool revertInstanceFromPrefab(Engine &engine, ECS::Entity &root, const std::string &asset_root, std::string *error)
    {
        return rebuildPrefabInstance(engine, root, asset_root, Json::object(), error);
    }

    size_t reloadPrefabInstances(Engine &engine, const std::string &source_rel_path, const std::string &asset_root,
                                 ECS::Entity skip_root)
    {
        ECS::World &world = engine.world();
        const std::string target = normalizeSlashes(source_rel_path);
        std::vector<ECS::Entity> roots;
        world.each<ECS::PrefabInstanceComponent>([&](ECS::Entity e, const ECS::PrefabInstanceComponent &pi) {
            if (e != skip_root && normalizeSlashes(pi.source) == target && !isOwnedByActivePrefab(world, e))
                roots.push_back(e);
        });
        size_t reloaded = 0;
        for (ECS::Entity e : roots)
        {
            if (!world.isAlive(e)) continue;
            const Json ov = computePrefabOverrides(engine, e, asset_root);
            if (rebuildPrefabInstance(engine, e, asset_root, ov, nullptr)) ++reloaded;
        }
        return reloaded;
    }

    bool applyInstanceToPrefab(Engine &engine, ECS::Entity root, const std::string &asset_root, std::string *error)
    {
        ECS::World &world = engine.world();
        auto *pi = world.getComponent<ECS::PrefabInstanceComponent>(root);
        if (!pi || pi->source.empty())
        {
            if (error) *error = "entity is not a linked Prefab instance";
            return false;
        }
        const std::string source = pi->source;
        const std::string path = resolvePrefabFile(engine, source, asset_root);

        // Capture sibling overrides against the OLD template BEFORE overwriting the file,
        // so siblings inherit the newly applied prefab properties instead of preserving stale defaults.
        const std::string target = normalizeSlashes(source);
        std::vector<std::pair<ECS::Entity, Json>> siblings;
        world.each<ECS::PrefabInstanceComponent>([&](ECS::Entity e, const ECS::PrefabInstanceComponent &other) {
            if (e != root && normalizeSlashes(other.source) == target && !isOwnedByActivePrefab(world, e))
                siblings.push_back({e, computePrefabOverrides(engine, e, asset_root)});
        });

        if (!savePrefabToFile(engine, root, path, asset_root, "", error)) return false;
        pi->overrides = Json::object();
        for (auto &[e, ov] : siblings)
        {
            if (!world.isAlive(e)) continue;
            rebuildPrefabInstance(engine, e, asset_root, ov, nullptr);
        }
        return true;
    }

    bool unpackPrefab(ECS::World &world, ECS::Entity root)
    {
        if (!root.valid() || !world.isAlive(root) || !world.hasComponent<ECS::PrefabInstanceComponent>(root))
            return false;
        world.removeComponent<ECS::PrefabInstanceComponent>(root);
        std::vector<ECS::Entity> members;
        world.each<ECS::PrefabMemberComponent>([&](ECS::Entity e, const ECS::PrefabMemberComponent &pm) {
            if (pm.owner_root == root.id) members.push_back(e);
        });
        for (ECS::Entity e : members) world.removeComponent<ECS::PrefabMemberComponent>(e);
        return true;
    }
}
