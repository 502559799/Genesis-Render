#include "particles/vfx_asset.hpp"

#include "ecs/components.hpp"
#include "external/json.hpp"
#include "resource/resource_types.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <unordered_set>

namespace Genesis::Particles
{
    namespace fs = std::filesystem;
    using Json = nlohmann::json;

    namespace
    {
        std::string lowerAscii(std::string s)
        {
            for (char &c : s) c = (char)std::tolower((unsigned char)c);
            return s;
        }

        std::string makeRelativePath(const std::string &path, const std::string &asset_root)
        {
            if (path.empty() || path.rfind("builtin:", 0) == 0 || path.rfind("rt:", 0) == 0) return path;
            if (asset_root.empty()) return path;
            std::error_code ec;
            const fs::path p = fs::weakly_canonical(fs::path(path), ec);
            const fs::path r = fs::weakly_canonical(fs::path(asset_root), ec);
            if (!ec)
            {
                const fs::path rel = fs::relative(p, r, ec);
                if (!ec && !rel.empty() && rel.native().rfind("..", 0) != 0)
                    return rel.generic_string();
            }
            return path;
        }

        std::string resolveAssetPath(const std::string &asset_root, const std::string &rel)
        {
            if (rel.empty() || rel.rfind("builtin:", 0) == 0 || rel.rfind("rt:", 0) == 0) return rel;
            const std::string stripped = rel.rfind("res://", 0) == 0 ? rel.substr(6) : rel;
            if (fs::path(stripped).is_absolute() || asset_root.empty()) return stripped;
            return ResourceIO::joinPath(asset_root, stripped);
        }

        std::string uniqueEntityName(const ECS::World &world, const std::string &desired)
        {
            const std::string base = desired.empty() ? "VFX" : desired;
            if (!world.findEntity(base).valid()) return base;
            for (int n = 2; n < 10000; ++n)
            {
                const std::string cand = base + "_" + std::to_string(n);
                if (!world.findEntity(cand).valid()) return cand;
            }
            return base + "_inst";
        }

        std::vector<ECS::Entity> collectSubtree(const ECS::World &world, ECS::Entity root)
        {
            std::vector<ECS::Entity> out;
            if (!root.valid() || !world.isAlive(root)) return out;
            std::unordered_set<ECS::EntityId> seen;
            out.push_back(root);
            seen.insert(root.id);
            for (size_t i = 0; i < out.size(); ++i)
            {
                for (ECS::Entity cand : world.childrenOf(out[i]))
                {
                    if (seen.insert(cand.id).second)
                        out.push_back(cand);
                }
            }
            return out;
        }

        Math::Vec3 readVec3(const Json &j, const char *key, const Math::Vec3 &fallback)
        {
            if (!j.contains(key) || !j[key].is_array() || j[key].size() != 3) return fallback;
            return Math::Vec3(j[key][0].get<float>(), j[key][1].get<float>(), j[key][2].get<float>());
        }
    } // namespace

    const char *vfxTemplateName(VfxTemplate tpl)
    {
        switch (tpl)
        {
            case VfxTemplate::ExplosionCombo: return "ExplosionCombo";
            case VfxTemplate::CampfireCombo: return "CampfireCombo";
            case VfxTemplate::SkillNovaCombo: return "SkillNovaCombo";
            case VfxTemplate::CometTrailCombo: return "CometTrailCombo";
            case VfxTemplate::HitImpactCombo: return "HitImpactCombo";
        }
        return "ExplosionCombo";
    }

    bool parseVfxTemplate(const std::string &name, VfxTemplate &out)
    {
        const std::string v = lowerAscii(name);
        if (v == "explosion" || v == "explosioncombo" || v == "explosion_combo") { out = VfxTemplate::ExplosionCombo; return true; }
        if (v == "campfire" || v == "campfirecombo" || v == "campfire_combo" || v == "fire_smoke") { out = VfxTemplate::CampfireCombo; return true; }
        if (v == "skillnova" || v == "skillnovacombo" || v == "skill_nova" || v == "skill_nova_combo") { out = VfxTemplate::SkillNovaCombo; return true; }
        if (v == "comet" || v == "comettrail" || v == "comettrailcombo" || v == "comet_trail") { out = VfxTemplate::CometTrailCombo; return true; }
        if (v == "hitimpact" || v == "hitimpactcombo" || v == "hit_impact") { out = VfxTemplate::HitImpactCombo; return true; }
        return false;
    }

    std::string saveVfxToText(const ECS::World &world, ECS::Entity root,
                              const std::string &asset_root,
                              const std::string &vfx_name, int indent)
    {
        const auto nodes = collectSubtree(world, root);
        Json doc;
        doc["vfx_version"] = 1;
        doc["name"] = vfx_name.empty() ? world.entityName(root) : vfx_name;
        float max_duration = 0.0f;
        bool any_looping = false;

        std::unordered_map<ECS::EntityId, std::string> local_name_by_id;
        std::unordered_map<std::string, std::string> world_to_local;
        const std::string root_name = world.entityName(root);
        const std::string prefix = root_name + "_";

        for (size_t i = 0; i < nodes.size(); ++i)
        {
            const ECS::Entity e = nodes[i];
            const std::string raw = world.entityName(e);
            std::string local = raw;
            if (i > 0 && raw.size() > prefix.size() && raw.rfind(prefix, 0) == 0)
                local = raw.substr(prefix.size());
            local_name_by_id[e.id] = local;
            world_to_local[raw] = local;
        }

        Json layers = Json::array();
        for (size_t i = 0; i < nodes.size(); ++i)
        {
            const ECS::Entity e = nodes[i];
            Json layer;
            layer["name"] = local_name_by_id[e.id];
            const auto *tr = world.getComponent<ECS::TransformComponent>(e);
            if (i == 0)
            {
                layer["parent"] = "";
                layer["position"] = {0.0f, 0.0f, 0.0f};
            }
            else
            {
                const ECS::Entity par = world.parentOf(e);
                layer["parent"] = (par.valid() && local_name_by_id.count(par.id)) ? local_name_by_id[par.id] : local_name_by_id[root.id];
                const Math::Vec3 p = tr ? tr->position : Math::Vec3(0.0f);
                layer["position"] = {p.x, p.y, p.z};
            }
            if (tr)
            {
                layer["rotation"] = {tr->rotation.x, tr->rotation.y, tr->rotation.z, tr->rotation.w};
                layer["scale"] = {tr->scale.x, tr->scale.y, tr->scale.z};
            }
            if (const auto *pe = world.getComponent<ECS::ParticleEmitterComponent>(e))
            {
                Json pej = Json::parse(saveEmitterConfig(*pe, 0));
                if (pej.contains("texture") && pej["texture"].is_string())
                    pej["texture"] = makeRelativePath(pej["texture"].get<std::string>(), asset_root);
                pej["vfx_asset"] = "";
                if (pej.contains("sub_emitters") && pej["sub_emitters"].is_array())
                {
                    for (auto &sub : pej["sub_emitters"])
                    {
                        const std::string target = sub.value("target", std::string());
                        if (auto it = world_to_local.find(target); it != world_to_local.end())
                            sub["target"] = it->second;
                    }
                }
                layer["particle_emitter"] = std::move(pej);
                max_duration = std::max(max_duration, pe->duration > 0.0f ? (pe->start_delay + pe->duration) : (pe->start_delay + pe->lifetime_max));
                any_looping |= (pe->looping && !pe->one_shot);
            }
            if (const auto *trail = world.getComponent<ECS::TrailRendererComponent>(e))
            {
                Json trj = Json::parse(saveTrailConfig(*trail, 0));
                if (trj.contains("texture") && trj["texture"].is_string())
                    trj["texture"] = makeRelativePath(trj["texture"].get<std::string>(), asset_root);
                layer["trail_renderer"] = std::move(trj);
                max_duration = std::max(max_duration, trail->lifetime);
                any_looping |= trail->emitting;
            }
            layers.push_back(std::move(layer));
        }
        doc["duration"] = max_duration > 0.0f ? max_duration : 2.0f;
        doc["looping"] = any_looping;
        doc["layers"] = std::move(layers);
        return doc.dump(indent) + "\n";
    }

    bool saveVfxToFile(const ECS::World &world, ECS::Entity root,
                       const std::string &vfx_path, const std::string &asset_root,
                       const std::string &vfx_name, std::string *error)
    {
        if (!root.valid() || !world.isAlive(root))
        {
            if (error) *error = "invalid VFX root entity";
            return false;
        }
        try
        {
            const fs::path p(vfx_path);
            if (p.has_parent_path()) fs::create_directories(p.parent_path());
            std::ofstream ofs(p, std::ios::binary);
            if (!ofs)
            {
                if (error) *error = "cannot open VFX file for writing: " + vfx_path;
                return false;
            }
            const std::string text = saveVfxToText(world, root, asset_root, vfx_name, 2);
            ofs.write(text.data(), (std::streamsize)text.size());
            return ofs.good();
        }
        catch (const std::exception &ex)
        {
            if (error) *error = ex.what();
            return false;
        }
    }

    VfxInstantiateResult instantiateVfxFromText(ECS::World &world, const std::string &json_text,
                                                const std::string &source_rel_path,
                                                const std::string &asset_root,
                                                ECS::Entity parent,
                                                const std::string &instance_name,
                                                const Math::Vec3 *override_position)
    {
        VfxInstantiateResult res;
        try
        {
            const Json doc = Json::parse(json_text);
            if (!doc.is_object()) throw std::runtime_error("VFX asset must be a JSON object");

            // Backward-compatible support for single-emitter JSON (version == 1 without vfx_version).
            if (!doc.contains("vfx_version") && doc.value("version", 0) == 1)
            {
                ECS::ParticleEmitterComponent pe;
                std::string err;
                if (!loadEmitterConfig(json_text, pe, &err)) throw std::runtime_error(err);
                if (pe.texture.empty()) pe.texture = "builtin:soft";
                else pe.texture = resolveAssetPath(asset_root, pe.texture);
                pe.vfx_asset = source_rel_path;
                const std::string ename = uniqueEntityName(world, instance_name.empty() ? "VfxEmitter" : instance_name);
                ECS::Entity e = world.createEntity(ename);
                auto &tr = world.addComponent<ECS::TransformComponent>(e);
                if (parent.valid() && world.isAlive(parent)) world.setParent(e, parent);
                if (override_position) tr.position = *override_position;
                tr.local_dirty = true;
                world.addComponent<ECS::ParticleEmitterComponent>(e, std::move(pe));
                res.ok = true;
                res.root = e;
                res.entities.push_back(e);
                return res;
            }

            if (doc.value("vfx_version", 0) != 1 || !doc.contains("layers") ||
                !doc["layers"].is_array() || doc["layers"].empty())
                throw std::runtime_error("expected vfx_version 1 and non-empty layers array");

            const auto &layers = doc["layers"];
            if (layers.size() > 64) throw std::runtime_error("VFX asset exceeds maximum 64 layers");

            const std::string base_root = !instance_name.empty()
                                              ? instance_name
                                              : doc.value("name", layers[0].value("name", std::string("VfxEffect")));
            const std::string root_actual = uniqueEntityName(world, base_root);

            std::unordered_map<std::string, ECS::Entity> by_local_name;
            std::unordered_map<std::string, std::string> local_to_actual;

            for (size_t i = 0; i < layers.size(); ++i)
            {
                const Json &layer = layers[i];
                if (!layer.is_object()) throw std::runtime_error("VFX layer must be an object");
                const std::string local_name = layer.value("name", i == 0 ? root_actual : ("Layer" + std::to_string(i)));
                const std::string actual_name = (i == 0)
                                                    ? root_actual
                                                    : uniqueEntityName(world, root_actual + "_" + local_name);
                ECS::Entity e = world.createEntity(actual_name);
                auto &tr = world.addComponent<ECS::TransformComponent>(e);
                if (i == 0)
                {
                    if (parent.valid() && world.isAlive(parent)) world.setParent(e, parent);
                    tr.position = override_position ? *override_position : readVec3(layer, "position", Math::Vec3(0.0f));
                }
                else
                {
                    const std::string parent_local = layer.value("parent", std::string());
                    if (auto it = by_local_name.find(parent_local); it != by_local_name.end())
                        world.setParent(e, it->second);
                    else if (res.root.valid())
                        world.setParent(e, res.root);
                    tr.position = readVec3(layer, "position", Math::Vec3(0.0f));
                }
                if (layer.contains("euler") && layer["euler"].is_array() && layer["euler"].size() == 3)
                {
                    const Math::Vec3 euler_deg = readVec3(layer, "euler", Math::Vec3(0.0f));
                    tr.rotation = Math::Quat::fromEuler(euler_deg * (Math::PI / 180.0f));
                }
                else if (layer.contains("rotation") && layer["rotation"].is_array() && layer["rotation"].size() == 4)
                {
                    tr.rotation = Math::Quat(layer["rotation"][0].get<float>(), layer["rotation"][1].get<float>(),
                                             layer["rotation"][2].get<float>(), layer["rotation"][3].get<float>())
                                      .normalized();
                }
                tr.scale = readVec3(layer, "scale", Math::Vec3(1.0f));
                tr.local_dirty = true;

                if (layer.contains("particle_emitter") && layer["particle_emitter"].is_object())
                {
                    ECS::ParticleEmitterComponent pe;
                    std::string err;
                    Json pej = layer["particle_emitter"];
                    if (!pej.contains("version")) pej["version"] = 1;
                    if (!loadEmitterConfig(pej.dump(), pe, &err))
                        throw std::runtime_error("layer '" + local_name + "' particle_emitter: " + err);
                    if (pe.texture.empty()) pe.texture = "builtin:soft";
                    else pe.texture = resolveAssetPath(asset_root, pe.texture);
                    if (i == 0 && !source_rel_path.empty()) pe.vfx_asset = source_rel_path;
                    pe.initialized = false;
                    pe.prewarm_remaining = pe.prewarm;
                    world.addComponent<ECS::ParticleEmitterComponent>(e, std::move(pe));
                }
                if (layer.contains("trail_renderer") && layer["trail_renderer"].is_object())
                {
                    ECS::TrailRendererComponent trail;
                    std::string err;
                    Json trj = layer["trail_renderer"];
                    if (!trj.contains("version")) trj["version"] = 1;
                    if (!loadTrailConfig(trj.dump(), trail, &err))
                        throw std::runtime_error("layer '" + local_name + "' trail_renderer: " + err);
                    if (trail.texture.empty()) trail.texture = "builtin:soft";
                    else trail.texture = resolveAssetPath(asset_root, trail.texture);
                    trail.initialized = false;
                    world.addComponent<ECS::TrailRendererComponent>(e, std::move(trail));
                }

                if (i == 0) res.root = e;
                by_local_name[local_name] = e;
                local_to_actual[local_name] = actual_name;
                res.entities.push_back(e);
            }

            // Remap sub-emitter target names to the instantiated sibling entities so multiple
            // instances of the same .vfx.json never collide in World::findEntity.
            for (ECS::Entity e : res.entities)
            {
                auto *pe = world.getComponent<ECS::ParticleEmitterComponent>(e);
                if (!pe) continue;
                for (auto &sub : pe->sub_emitters)
                {
                    if (auto it = local_to_actual.find(sub.target); it != local_to_actual.end())
                        sub.target = it->second;
                }
            }

            res.ok = true;
            return res;
        }
        catch (const std::exception &ex)
        {
            for (ECS::Entity e : res.entities)
                if (world.isAlive(e)) world.destroyEntity(e);
            res.entities.clear();
            res.root = ECS::nullEntity();
            res.ok = false;
            res.error = ex.what();
            return res;
        }
    }

    VfxInstantiateResult instantiateVfxFromFile(ECS::World &world, const std::string &vfx_path,
                                                const std::string &asset_root,
                                                ECS::Entity parent,
                                                const std::string &instance_name,
                                                const Math::Vec3 *override_position)
    {
        VfxInstantiateResult res;
        const std::string resolved = resolveAssetPath(asset_root, vfx_path);
        std::string text;
        if (!ResourceIO::readFileText(resolved, text))
        {
            res.error = "cannot read VFX asset: " + vfx_path;
            return res;
        }
        const std::string rel = makeRelativePath(resolved, asset_root);
        return instantiateVfxFromText(world, text, rel, asset_root, parent, instance_name, override_position);
    }

    VfxInstantiateResult instantiateVfxTemplate(ECS::World &world, VfxTemplate tpl,
                                                ECS::Entity parent,
                                                const std::string &instance_name,
                                                const Math::Vec3 &position)
    {
        VfxInstantiateResult res;
        const std::string base = instance_name.empty() ? vfxTemplateName(tpl) : instance_name;
        const std::string root_name = uniqueEntityName(world, base);
        ECS::Entity root = world.createEntity(root_name);
        auto &rtr = world.addComponent<ECS::TransformComponent>(root);
        if (parent.valid() && world.isAlive(parent)) world.setParent(root, parent);
        rtr.position = position;
        rtr.local_dirty = true;
        res.root = root;
        res.entities.push_back(root);

        auto addChild = [&](const std::string &suffix, const Math::Vec3 &offset) -> ECS::Entity {
            ECS::Entity c = world.createEntity(uniqueEntityName(world, root_name + "_" + suffix));
            auto &tr = world.addComponent<ECS::TransformComponent>(c);
            world.setParent(c, root);
            tr.position = offset;
            tr.local_dirty = true;
            res.entities.push_back(c);
            return c;
        };

        switch (tpl)
        {
            case VfxTemplate::ExplosionCombo:
            {
                // Core stretched spark blast on root, plus shockwave ring, smoke plume, and collision sub-sparks.
                ECS::ParticleEmitterComponent blast;
                applyPreset(blast, ParticlePreset::Explosion);
                blast.seed = 401;

                ECS::Entity sub_smoke = addChild("DeathSmoke", Math::Vec3(0.0f));
                ECS::ParticleEmitterComponent smoke;
                applyPreset(smoke, ParticlePreset::Smoke);
                smoke.emitting = false;
                smoke.emission_rate = 0.0f;
                smoke.capacity = 320;
                smoke.lifetime_min = 0.8f; smoke.lifetime_max = 1.6f;
                smoke.speed_min = 0.25f; smoke.speed_max = 0.9f;
                smoke.base_size = 0.42f;
                smoke.texture = "builtin:smoke";
                smoke.seed = 402;
                world.addComponent<ECS::ParticleEmitterComponent>(sub_smoke, std::move(smoke));

                blast.sub_emitters.push_back({
                    ECS::SubEmitterTrigger::OnDeath,
                    world.entityName(sub_smoke),
                    1,
                    0.35f,
                    0.15f,
                });
                world.addComponent<ECS::ParticleEmitterComponent>(root, std::move(blast));

                ECS::Entity ring_ent = addChild("ShockwaveRing", Math::Vec3(0.0f, 0.06f, 0.0f));
                ECS::ParticleEmitterComponent ring;
                applyPreset(ring, ParticlePreset::SkillNova);
                ring.duration = 2.4f; ring.looping = true;
                ring.base_size = 1.6f;
                ring.lifetime_min = ring.lifetime_max = 0.65f;
                ring.color_gradient = {{0.0f, {1.0f, 0.92f, 0.55f, 0.95f}},
                                       {0.4f, {1.0f, 0.42f, 0.08f, 0.72f}},
                                       {1.0f, {0.45f, 0.06f, 0.02f, 0.0f}}};
                ring.size_curve = {{0.0f, 0.25f}, {0.35f, 1.35f}, {1.0f, 2.3f}};
                ring.bursts = {{0.0f, 1, 1, 0.1f}};
                ring.seed = 403;
                world.addComponent<ECS::ParticleEmitterComponent>(ring_ent, std::move(ring));

                ECS::Entity flash_ent = addChild("CoreFlash", Math::Vec3(0.0f, 0.15f, 0.0f));
                ECS::ParticleEmitterComponent flash;
                flash.capacity = 32; flash.emission_rate = 0.0f; flash.duration = 2.4f; flash.looping = true;
                flash.lifetime_min = flash.lifetime_max = 0.26f;
                flash.speed_min = flash.speed_max = 0.0f;
                flash.base_size = 1.55f; flash.texture = "builtin:soft";
                flash.blend_mode = ECS::BlendMode::Additive; flash.additive = true;
                flash.bursts = {{0.0f, 2, 1, 0.1f}};
                flash.color_gradient = {{0.0f, {1.0f, 0.98f, 0.85f, 1.0f}},
                                        {0.45f, {1.0f, 0.55f, 0.12f, 0.8f}},
                                        {1.0f, {0.8f, 0.1f, 0.02f, 0.0f}}};
                flash.size_curve = {{0.0f, 0.45f}, {0.25f, 1.25f}, {1.0f, 0.2f}};
                flash.seed = 404;
                world.addComponent<ECS::ParticleEmitterComponent>(flash_ent, std::move(flash));
                break;
            }
            case VfxTemplate::CampfireCombo:
            {
                ECS::ParticleEmitterComponent fire;
                applyPreset(fire, ParticlePreset::Fire);
                fire.texture = "builtin:smoke";
                fire.prewarm = 0.8f; fire.seed = 501;
                world.addComponent<ECS::ParticleEmitterComponent>(root, std::move(fire));

                ECS::Entity smoke_ent = addChild("Smoke", Math::Vec3(0.0f, 0.45f, 0.0f));
                ECS::ParticleEmitterComponent smoke;
                applyPreset(smoke, ParticlePreset::Smoke);
                smoke.texture = "builtin:smoke";
                smoke.prewarm = 1.2f; smoke.seed = 502;
                world.addComponent<ECS::ParticleEmitterComponent>(smoke_ent, std::move(smoke));

                ECS::Entity embers_ent = addChild("Embers", Math::Vec3(0.0f, 0.15f, 0.0f));
                ECS::ParticleEmitterComponent embers;
                applyPreset(embers, ParticlePreset::Sparks);
                embers.emission_rate = 24.0f; embers.speed_min = 1.1f; embers.speed_max = 2.4f;
                embers.gravity = Math::Vec3(0.0f, 0.9f, 0.0f); embers.turbulence = 2.5f;
                embers.texture = "builtin:spark"; embers.render_mode = ECS::ParticleRenderMode::StretchedBillboard;
                embers.collision_enabled = false; embers.prewarm = 0.6f; embers.seed = 503;
                world.addComponent<ECS::ParticleEmitterComponent>(embers_ent, std::move(embers));
                break;
            }
            case VfxTemplate::SkillNovaCombo:
            {
                ECS::ParticleEmitterComponent ring;
                applyPreset(ring, ParticlePreset::SkillNova);
                ring.seed = 601;
                world.addComponent<ECS::ParticleEmitterComponent>(root, std::move(ring));

                ECS::Entity vortex_ent = addChild("ArcaneVortex", Math::Vec3(0.0f, 0.12f, 0.0f));
                ECS::ParticleEmitterComponent vortex;
                applyPreset(vortex, ParticlePreset::Magic);
                vortex.vortex_strength = 6.5f; vortex.radial_acceleration = -1.2f;
                vortex.texture = "builtin:star";
                vortex.trail_enabled = true; vortex.trail_segments = 8; vortex.trail_lifetime = 0.28f;
                vortex.prewarm = 0.6f; vortex.seed = 602;
                world.addComponent<ECS::ParticleEmitterComponent>(vortex_ent, std::move(vortex));
                break;
            }
            case VfxTemplate::CometTrailCombo:
            {
                ECS::ParticleEmitterComponent comet;
                applyPreset(comet, ParticlePreset::Trail);
                comet.prewarm = 0.35f; comet.seed = 701;
                world.addComponent<ECS::ParticleEmitterComponent>(root, std::move(comet));

                ECS::TrailRendererComponent ribbon;
                applyTrailPreset(ribbon, TrailPreset::EnergyRibbon);
                world.addComponent<ECS::TrailRendererComponent>(root, std::move(ribbon));
                break;
            }
            case VfxTemplate::HitImpactCombo:
            {
                ECS::ParticleEmitterComponent hit;
                applyPreset(hit, ParticlePreset::HitImpact);
                hit.seed = 801;
                world.addComponent<ECS::ParticleEmitterComponent>(root, std::move(hit));

                ECS::Entity ring_ent = addChild("ImpactRing", Math::Vec3(0.0f, 0.04f, 0.0f));
                ECS::ParticleEmitterComponent ring;
                applyPreset(ring, ParticlePreset::SkillNova);
                ring.one_shot = true; ring.duration = 0.0f; ring.capacity = 2; ring.bursts.clear();
                ring.base_size = 0.9f; ring.lifetime_min = ring.lifetime_max = 0.32f;
                ring.seed = 802;
                world.addComponent<ECS::ParticleEmitterComponent>(ring_ent, std::move(ring));
                break;
            }
        }
        res.ok = true;
        return res;
    }
} // namespace Genesis::Particles
