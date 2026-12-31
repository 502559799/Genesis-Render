/*
 * Genesis Render Editor - Unified Schema v2 Scene IO Bridge
 */
#include "editor/bridge/scene_io_bridge.hpp"
#include "assets/asset_pipeline.hpp"
#include "editor/core/component_registry.hpp"
#include "editor/core/scene_templates.hpp"

#include "json.hpp"
#include "renderer/pipeline_graph.hpp"
#include "scene/scene_loader.hpp"
#include "scene/vision_json.hpp"
#include "game/world_2d.hpp"
#include "game/ui_layout.hpp"
#include "scene/prefab.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>

namespace Genesis
{
    namespace Editor
    {
        namespace
        {
            using Json = nlohmann::json;

            Json jVec2(const Math::Vec2 &v) { return Json::array({v.x, v.y}); }
            Json jVec3(const Math::Vec3 &v) { return Json::array({v.x, v.y, v.z}); }
            Json jQuat(const Math::Quat &q) { return Json::array({q.x, q.y, q.z, q.w}); }
            Json jCol(const Math::Color &c) { return Json::array({c.r, c.g, c.b, c.a}); }

            std::string resolveAsset(const std::string &root, const std::string &path)
            {
                return (std::filesystem::path(root) / (path.rfind("res://", 0) == 0 ? path.substr(6) : path)).string();
            }

            bool validateDocument(const Json &doc, const std::string &root, std::string *error)
            {
                if (doc.contains("render") && doc["render"].contains("pipeline_graph"))
                {
                    Render::PipelineGraph graph;
                    auto embedded = doc["render"]["pipeline_graph"];
                    embedded["solo_node"] = 0;
                    if (!graph.loadFromJson(embedded.dump(), error)) return false;
                    for (const auto &node : graph.nodes())
                        if (node.live && node.enabled && !node.asset.empty() && !ResourceIO::fileExists(resolveAsset(root, node.asset)))
                        {
                            if (error) *error = "Missing pipeline asset: " + node.asset;
                            return false;
                        }
                }
                if (doc.contains("entities"))
                {
                    if (!doc["entities"].is_array()) throw std::runtime_error("Invalid scene entities");
                    for (const auto &entity : doc["entities"])
                    {
                        if (!entity.is_object()) throw std::runtime_error("Invalid scene entity");
                        if (entity.contains("hinge_other") && !entity["hinge_other"].is_number())
                            throw std::runtime_error("Invalid hinge_other");
                        // Reject invalid capture requests before replacing the current document.
                        if (entity.contains("components")) Scene::VisionJson::validate(entity["components"]);
                        const Json &mesh = entity.contains("mesh") ? entity["mesh"] :
                            entity.contains("components") && entity["components"].contains("mesh") ?
                                entity["components"]["mesh"] : entity;
                        if (!mesh.contains("model")) continue;
                        const auto model = mesh["model"].get<std::string>();
                        const auto fallback = mesh.value("fallback_model", std::string{});
                        if (!ResourceIO::fileExists(resolveAsset(root, model)) &&
                            (fallback.empty() || !ResourceIO::fileExists(resolveAsset(root, fallback))))
                        {
                            if (error) *error = "Missing model: " + model;
                            return false;
                        }
                    }
                }
                return true;
            }

            Math::Vec2 rVec2(const Json &j, const Math::Vec2 &fb)
            {
                if (!j.is_array() || j.size() < 2) return fb;
                return Math::Vec2(j[0].get<float>(), j[1].get<float>());
            }
            Math::Vec3 rVec3(const Json &j, const Math::Vec3 &fb)
            {
                if (!j.is_array() || j.size() < 3) return fb;
                return Math::Vec3(j[0].get<float>(), j[1].get<float>(), j[2].get<float>());
            }
            Math::Quat rQuat(const Json &j, const Math::Quat &fb)
            {
                if (!j.is_array() || j.size() < 4) return fb;
                return Math::Quat(j[0].get<float>(), j[1].get<float>(), j[2].get<float>(), j[3].get<float>()).normalized();
            }
            Math::Color rCol(const Json &j, const Math::Color &fb)
            {
                if (!j.is_array() || j.size() < 3) return fb;
                return Math::Color(j[0].get<float>(), j[1].get<float>(), j[2].get<float>(),
                                   j.size() > 3 ? j[3].get<float>() : 1.0f);
            }

            std::string makeRel(const std::string &path, const std::string &asset_root)
            {
                if (path.empty() || asset_root.empty()) return path;
                if (path.rfind("builtin:", 0) == 0 || path.rfind("rt:", 0) == 0) return path;
                std::error_code ec;
                std::filesystem::path rel = std::filesystem::relative(
                    std::filesystem::path(path), std::filesystem::path(asset_root), ec);
                if (!ec && !rel.empty())
                {
                    const std::string s = rel.generic_string();
                    if (s.rfind("..", 0) != 0) return s;
                }
                return path;
            }

            std::string luaEscape(const std::string &s)
            {
                std::string out;
                for (char c : s)
                {
                    if (c == '\\' || c == '"') out.push_back('\\');
                    if (c != '\r' && c != '\n') out.push_back(c);
                }
                return out;
            }

            Json serializeMetaJson(const EditorMetaComponent &m, const std::string &asset_root)
            {
                Json mj;
                mj["uid"] = m.uid;
                mj["kind"] = nodeKindName(m.kind);
                mj["visible"] = m.visible;
                mj["locked"] = m.locked;
                mj["expanded"] = m.expanded;
                if (isNodeKind2D(m.kind))
                {
                    mj["canvas"] = {
                        {"pos", jVec2(m.canvas_pos)},
                        {"rot", m.canvas_rot_deg},
                        {"scale", jVec2(m.canvas_scale)},
                        {"size", jVec2(m.canvas_size)},
                        {"color", jCol(m.canvas_color)},
                        {"text", m.canvas_text},
                        {"texture", makeRel(m.canvas_texture, asset_root)},
                        {"font_size", m.canvas_font_size},
                        {"z_index", m.z_index},
                    };
                }
                if (m.motion.enabled)
                {
                    mj["motion"] = {
                        {"enabled", true},
                        {"center", jVec3(m.motion.center)},
                        {"radius_x", m.motion.radius_x},
                        {"radius_z", m.motion.radius_z},
                        {"angular_speed", m.motion.angular_speed},
                        {"phase", m.motion.phase},
                        {"bob_amplitude", m.motion.bob_amplitude},
                        {"bob_speed", m.motion.bob_speed},
                        {"bob_phase", m.motion.bob_phase},
                        {"yaw_deg_per_sec", m.motion.yaw_deg_per_sec},
                    };
                }
                return mj;
            }

            void deserializeMetaJson(EditorMetaComponent &m, const Json &mj, const std::string &asset_root)
            {
                m.uid = mj.value("uid", m.uid);
                if (mj.contains("kind") && mj["kind"].is_string())
                    m.kind = nodeKindFromName(mj["kind"].get<std::string>());
                m.visible = mj.value("visible", true);
                m.locked = mj.value("locked", false);
                m.expanded = mj.value("expanded", true);
                if (mj.contains("canvas") && mj["canvas"].is_object())
                {
                    const Json &cj = mj["canvas"];
                    m.canvas_pos = rVec2(cj.value("pos", Json::array()), m.canvas_pos);
                    m.canvas_rot_deg = cj.value("rot", 0.0f);
                    m.canvas_scale = rVec2(cj.value("scale", Json::array()), m.canvas_scale);
                    m.canvas_size = rVec2(cj.value("size", Json::array()), m.canvas_size);
                    m.canvas_color = rCol(cj.value("color", Json::array()), m.canvas_color);
                    m.canvas_text = cj.value("text", m.canvas_text);
                    const std::string tex = cj.value("texture", std::string());
                    if (!tex.empty() && tex.rfind("builtin:", 0) != 0 && !std::filesystem::path(tex).is_absolute())
                        m.canvas_texture = ResourceIO::joinPath(asset_root, tex);
                    else
                        m.canvas_texture = tex;
                    m.canvas_font_size = cj.value("font_size", 22.0f);
                    m.z_index = cj.value("z_index", 0);
                }
                if (mj.contains("motion") && mj["motion"].is_object())
                {
                    const Json &mot = mj["motion"];
                    m.motion.enabled = mot.value("enabled", false);
                    m.motion.center = rVec3(mot.value("center", Json::array()), m.motion.center);
                    m.motion.radius_x = mot.value("radius_x", m.motion.radius_x);
                    m.motion.radius_z = mot.value("radius_z", m.motion.radius_z);
                    m.motion.angular_speed = mot.value("angular_speed", m.motion.angular_speed);
                    m.motion.phase = mot.value("phase", m.motion.phase);
                    m.motion.bob_amplitude = mot.value("bob_amplitude", m.motion.bob_amplitude);
                    m.motion.bob_speed = mot.value("bob_speed", m.motion.bob_speed);
                    m.motion.bob_phase = mot.value("bob_phase", m.motion.bob_phase);
                    m.motion.yaw_deg_per_sec = mot.value("yaw_deg_per_sec", m.motion.yaw_deg_per_sec);
                }
            }
        } // namespace

        bool SceneIoBridge::hasParametricMotionNodes(const ECS::World &world)
        {
            for (ECS::Entity e : world.entities())
            {
                const auto *m = metaOf(world, e);
                if (m && !m->hidden_internal && m->motion.enabled)
                    return true;
            }
            return false;
        }

        std::string SceneIoBridge::buildParametricMotionLua(const ECS::World &world)
        {
            std::ostringstream s;
            s << "-- Auto-generated by Genesis Editor for parametric orbit/bob/spin tracks\n";
            s << "local elapsed = 0.0\nlocal actors = {}\n\nfunction start(self_id)\n";
            size_t idx = 1;
            for (ECS::Entity e : world.entities())
            {
                const auto *m = metaOf(world, e);
                if (!m || m->hidden_internal || !m->motion.enabled) continue;
                s << "  actors[" << idx++ << "] = genesis.entity_find(\""
                  << luaEscape(world.entityName(e)) << "\")\n";
            }
            s << "end\n\nfunction tick(dt, self_id)\n  elapsed = elapsed + dt\n";
            idx = 1;
            for (ECS::Entity e : world.entities())
            {
                const auto *m = metaOf(world, e);
                if (!m || m->hidden_internal || !m->motion.enabled) continue;
                const auto &mot = m->motion;
                Math::Vec3 base_euler(0.0f);
                if (const auto *t = world.getComponent<ECS::TransformComponent>(e))
                    base_euler = t->eulerAnglesDegrees();
                s << "  do\n    local ent = actors[" << idx++ << "]\n    if ent then\n"
                  << "      local a = elapsed * (" << mot.angular_speed << ") + (" << mot.phase << ")\n"
                  << "      local px = (" << mot.center.x << ") + math.sin(a) * (" << mot.radius_x << ")\n"
                  << "      local py = (" << mot.center.y << ") + math.sin(elapsed * (" << mot.bob_speed << ") + ("
                  << mot.bob_phase << ")) * (" << mot.bob_amplitude << ")\n"
                  << "      local pz = (" << mot.center.z << ") + math.cos(a) * (" << mot.radius_z << ")\n";
                if (std::fabs(mot.radius_x) > 1e-5f || std::fabs(mot.radius_z) > 1e-5f || std::fabs(mot.bob_amplitude) > 1e-5f)
                    s << "      genesis.set_position(ent, px, py, pz)\n";
                if (std::fabs(mot.yaw_deg_per_sec) > 1e-5f)
                {
                    s << "      genesis.set_rotation(ent, " << base_euler.x << ", "
                      << base_euler.y << " + elapsed * (" << mot.yaw_deg_per_sec << "), "
                      << base_euler.z << ")\n";
                }
                s << "    end\n  end\n";
            }
            s << "end\n";
            return s.str();
        }

        std::string SceneIoBridge::serializeSceneToText(Engine &engine,
                                                        const std::string &scene_name,
                                                        const std::string &asset_root,
                                                        const EditorCameraPersistState *view_state,
                                                        bool bake_runtime_fallbacks,
                                                        const std::string &generated_motion_script_rel)
        {
            // Temporarily hide internal editor-only helper entities by stripping them from JSON
            const std::string raw = Scene::saveToText(engine, asset_root, scene_name, 2);
            Json doc = Json::parse(raw, nullptr, false);
            if (doc.is_discarded()) doc = Json::object();

            ECS::World &world = engine.world();
            std::unordered_map<std::string, ECS::Entity> by_name;
            for (ECS::Entity e : world.entities())
                by_name[world.entityName(e)] = e;

            // Filter internal entities and optionally bake 2D CanvasItems + MainCamera fallback
            Json clean_entities = Json::array();
            Json nodes_meta = Json::object();
            bool has_active_camera = false;
            bool has_named_main_camera = false;
            bool screen_media = false, world_content = false;

            if (doc.contains("entities") && doc["entities"].is_array())
            {
                for (Json &ej : doc["entities"])
                {
                    const std::string ename = ej.value("name", std::string());
                    auto it = by_name.find(ename);
                    if (it == by_name.end()) continue;
                    ECS::Entity e = it->second;
                    const auto *meta = metaOf(world, e);
                    if (meta && meta->hidden_internal) continue;

                    if (meta) nodes_meta[ename] = serializeMetaJson(*meta, asset_root);
                    if (meta && bake_runtime_fallbacks)
                    {
                        const bool has_media = ej.contains("components") &&
                            (ej["components"].contains("sprite") || ej["components"].contains("video"));
                        world_content |= ej.contains("mesh") ||
                            (ej.contains("components") &&
                             (ej["components"].contains("gaussian_splat") || ej["components"].contains("particle_emitter") ||
                              ej["components"].contains("trail_renderer")));
                        if (has_media)
                            for (const char *key : {"sprite", "video"})
                                if (ej["components"].contains(key))
                                {
                                    const bool screen = ej["components"][key].value("screen_space", true);
                                    screen_media |= screen;
                                    world_content |= !screen;
                                }
                        // An inactive CanvasItem texture may even point at a deleted file.
                        // Keep it in the project, but do not make it a package dependency.
                        if (has_media) nodes_meta[ename].erase("canvas");

                        // The standalone loader has no editor tree. Bake the effective
                        // visibility into the package only, retaining local switches for re-import.
                        const bool visible_in_tree = isVisibleInTree(world, e);
                        if (!visible_in_tree && ej.contains("components") && ej["components"].contains("gaussian_splat"))
                        {
                            auto &gs = ej["components"]["gaussian_splat"];
                            nodes_meta[ename]["media_visible"]["gaussian_splat"] = gs.at("visible");
                            gs["visible"] = false;
                        }
                        if (!visible_in_tree && ej.contains("components") && ej["components"].contains("camera_capture"))
                        {
                            auto &capture = ej["components"]["camera_capture"];
                            nodes_meta[ename]["capture_enabled"] = capture.at("enabled");
                            capture["enabled"] = false;
                        }
                        bool has_world2d = false;
                        for (const auto *key : {"tilemap", "physics2d", "camera2d", "ui_layout"})
                        {
                            if (!ej.contains("components") || !ej["components"].contains(key)) continue;
                            has_world2d = true;
                            screen_media = true;
                            if (visible_in_tree) continue;
                            auto &component = ej["components"][key];
                            const char *field = std::string_view(key) == "camera2d" ? "active" : "visible";
                            nodes_meta[ename]["world2d_visible"][key] = component.value(field, true);
                            component[field] = false;
                        }
                        if (ej.contains("prefab") || (ej.contains("components") && ej["components"].contains("ui_widget")))
                        {
                            has_world2d = true;
                            screen_media = true;
                        }
                        if (has_world2d) nodes_meta[ename].erase("canvas");
                        if (!visible_in_tree && ej.contains("mesh")) ej["mesh"]["visible"] = false;
                        if (has_media && !visible_in_tree)
                        {
                            auto &components = ej["components"];
                            for (const char *key : {"sprite", "video"})
                            {
                                if (!components.contains(key)) continue;
                                nodes_meta[ename]["media_visible"][key] = components[key].value("visible", true);
                                components[key]["visible"] = false;
                            }
                        }

                        // Only plain, visible CanvasItems need a runtime fallback.
                        if (visible_in_tree && !has_media && !has_world2d && isNodeKind2D(meta->kind))
                        {
                            if (!ej.contains("components") || !ej["components"].is_object())
                                ej["components"] = Json::object();
                            if (meta->kind == EditorNodeKind::Label2D && !ej["components"].contains("text"))
                            {
                                ej["components"]["text"] = {
                                    {"text", meta->canvas_text},
                                    {"size", std::max(0.12f, meta->canvas_font_size * 0.012f)},
                                    {"color", jCol(meta->canvas_color)},
                                    {"offset", Json::array({meta->canvas_pos.x, meta->canvas_pos.y, 0.0f})},
                                    {"outline", 0.14f},
                                    {"outline_color", Json::array({0.0f, 0.0f, 0.0f, 0.8f})},
                                    {"billboard", false},
                                    {"screen_space", true},
                                    {"depth_test", false},
                                    {"visible", true},
                                };
                            }
                            else if (meta->kind == EditorNodeKind::Sprite2D || meta->kind == EditorNodeKind::ColorRect2D)
                            {
                                const std::string tex = meta->canvas_texture.empty()
                                                            ? "builtin:soft"
                                                            : makeRel(meta->canvas_texture, asset_root);
                                nodes_meta[ename]["baked_sprite"] = true;
                                ej["components"]["sprite"] = {
                                    {"texture", tex},
                                    {"columns", 1u},
                                    {"rows", 1u},
                                    {"frame_count", 1u},
                                    {"fps", 1.0f},
                                    {"loop", true},
                                    {"playing", false},
                                    {"screen_space", true},
                                    {"size", std::max(4.0f, meta->canvas_size.x * meta->canvas_scale.x)},
                                    {"rotation_degrees", meta->canvas_rot_deg},
                                    {"z_index", meta->z_index},
                                    {"screen_position", Json::array({meta->canvas_pos.x, meta->canvas_pos.y, 0.0f})},
                                    {"tint", jCol(meta->canvas_color)},
                                    {"depth_test", false},
                                };
                            }
                        }
                    }

                    if (ej.contains("components") && ej["components"].contains("camera"))
                    {
                        if (ename == "MainCamera" || ename == "Camera") has_named_main_camera = true;
                        if (ej["components"]["camera"].value("active", false)) has_active_camera = true;
                    }
                    clean_entities.push_back(std::move(ej));
                }
            }

            if (bake_runtime_fallbacks)
            {
                // Ensure Asset Package Browser always gets an active orbitable camera
                if (!has_active_camera && (world_content || (!Game::activeCamera2D(world) && !Game::hasUICanvas(world))))
                {
                    bool promoted = false;
                    for (Json &ej : clean_entities)
                    {
                        if (ej.contains("components") && ej["components"].contains("camera"))
                        {
                            ej["components"]["camera"]["active"] = true;
                            promoted = true;
                            break;
                        }
                    }
                    if (!promoted && screen_media && !world_content)
                    {
                        // A canvas-only project without a camera uses the Game
                        // view's background. An orbit camera would rotate it.
                        const auto &cam = engine.render().camera();
                        clean_entities.push_back({
                            {"name", "MainCamera"},
                            {"transform", {{"position", jVec3(cam.position)}, {"rotation", jQuat(cam.rotation)}}},
                            {"components", {{"camera", {{"active", true}, {"fov", cam.fov_degrees},
                                {"near", cam.near_plane}, {"far", cam.far_plane},
                                {"orthographic", cam.orthographic}, {"ortho_size", cam.ortho_size}}}}},
                        });
                    }
                    else if (!promoted)
                    {
                        const EditorCameraPersistState fallback_cam = view_state ? *view_state : EditorCameraPersistState{};
                        const float yaw = Math::toRadians(fallback_cam.orbit_yaw_deg);
                        const float pitch = Math::toRadians(fallback_cam.orbit_pitch_deg);
                        const Math::Vec3 dir(std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw));
                        const Math::Vec3 pos = fallback_cam.orbit_target + dir * fallback_cam.orbit_distance;
                        const Math::Quat rot = Math::Quat::lookRotation(fallback_cam.orbit_target - pos, Math::Vec3(0.0f, 1.0f, 0.0f));
                        clean_entities.push_back({
                            {"name", has_named_main_camera ? "RuntimeCamera" : "MainCamera"},
                            {"transform", {{"position", jVec3(pos)}, {"rotation", jQuat(rot)}, {"scale", Json::array({1.0f, 1.0f, 1.0f})}}},
                            {"components", {
                                {"camera", {{"fov", fallback_cam.fov_deg}, {"near", 0.05f}, {"far", 500.0f}, {"active", true}, {"clear_color", Json::array({0.05f, 0.06f, 0.09f, 1.0f})}}},
                                {"controller", {{"mode", "orbit"}, {"target", jVec3(fallback_cam.orbit_target)}, {"distance", fallback_cam.orbit_distance}, {"yaw", fallback_cam.orbit_yaw_deg}, {"pitch", fallback_cam.orbit_pitch_deg}, {"move_speed", 4.0f}}},
                            }},
                        });
                    }
                }

                if (!generated_motion_script_rel.empty())
                {
                    clean_entities.push_back({
                        {"name", "__EditorMotionDriver"},
                        {"transform", {{"position", Json::array({0.0f, 0.0f, 0.0f})}, {"rotation", Json::array({0.0f, 0.0f, 0.0f, 1.0f})}, {"scale", Json::array({1.0f, 1.0f, 1.0f})}}},
                        {"components", {{"script", {{"path", generated_motion_script_rel}, {"language", "lua"}, {"enabled", true}}}}},
                    });
                }
            }

            doc["entities"] = std::move(clean_entities);

            Json editor_block = Json::object();
            // An inactive graph is an editable draft, never a runtime dependency.
            if (!bake_runtime_fallbacks && !engine.render().settings().use_pipeline_graph)
            {
                auto &draft = editor_block["pipeline_draft"];
                draft = Json::parse(engine.render().pipelineGraph().saveToJson());
                draft["solo_node"] = 0;
                for (auto &node : draft["nodes"])
                {
                    if (!node.contains("asset")) continue;
                    const auto path = node["asset"].get<std::string>();
                    const auto rel = std::filesystem::path(path).lexically_relative(asset_root);
                    if (!rel.empty() && *rel.begin() != "..") node["asset"] = rel.generic_string();
                }
            }
            editor_block["generator"] = "Genesis Editor 2.0";
            editor_block["nodes"] = std::move(nodes_meta);
            if (view_state)
            {
                editor_block["viewport"] = {
                    {"orbit_target", jVec3(view_state->orbit_target)},
                    {"orbit_distance", view_state->orbit_distance},
                    {"orbit_yaw", view_state->orbit_yaw_deg},
                    {"orbit_pitch", view_state->orbit_pitch_deg},
                    {"fov", view_state->fov_deg},
                    {"orthographic", view_state->orthographic},
                    {"ortho_size", view_state->ortho_size},
                    {"canvas2d_pan", jVec2(view_state->canvas2d_pan)},
                    {"canvas2d_zoom", view_state->canvas2d_zoom},
                    {"workspace", view_state->active_workspace},
                };
            }
            doc["editor"] = std::move(editor_block);
            return doc.dump(2) + "\n";
        }

        bool SceneIoBridge::saveSceneToFile(Engine &engine,
                                            const std::string &file_path,
                                            const std::string &scene_name,
                                            const std::string &asset_root,
                                            const EditorCameraPersistState *view_state,
                                            std::string *error)
        {
            try
            {
                if (!Scene::validatePipelineForSave(engine, error)) return false;
                const std::filesystem::path target(file_path);
                if (target.has_parent_path())
                    std::filesystem::create_directories(target.parent_path());
                const std::filesystem::path tmp = target.string() + ".tmp";
                const std::string payload = serializeSceneToText(engine, scene_name, asset_root, view_state, false);
                const auto &root = asset_root.empty() ? engine.config().asset_dir : asset_root;
                const auto doc = Json::parse(payload);
                if (!Scene::validateEntityHierarchy(doc, error) ||
                    !Scene::validateMaterialGraphs(doc, root, error) ||
                    !validateDocument(doc, root, error)) return false;
                {
                    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                    if (!out.is_open())
                    {
                        if (error) *error = "Cannot open file for writing: " + file_path;
                        return false;
                    }
                    out.write(payload.data(), (std::streamsize)payload.size());
                    out.flush();
                    if (!out)
                    {
                        if (error) *error = "Disk write failed: " + file_path;
                        return false;
                    }
                }
                std::error_code ec;
                std::filesystem::rename(tmp, target, ec);
                if (ec)
                {
                    std::filesystem::copy_file(tmp, target, std::filesystem::copy_options::overwrite_existing, ec);
                    if (ec)
                    {
                        if (error) *error = "Cannot replace scene: " + ec.message();
                        return false;
                    }
                    std::filesystem::remove(tmp, ec);
                }
                if (engine.hasAssets()) engine.assets().scan();
                return true;
            }
            catch (const std::exception &ex)
            {
                if (error) *error = ex.what();
                return false;
            }
        }

        bool SceneIoBridge::loadSceneFromText(Engine &engine,
                                              const std::string &json_text,
                                              const std::string &asset_root,
                                              UidGenerator &uids,
                                              std::string *out_scene_name,
                                              EditorCameraPersistState *out_view_state,
                                              std::string *error,
                                              const std::function<void()> &before_replace)
        {
            Json doc = Json::parse(json_text, nullptr, false);
            if (doc.is_discarded() || !doc.is_object())
            {
                if (error) *error = "Invalid JSON scene document";
                return false;
            }

            const std::string root = asset_root.empty() ? engine.config().asset_dir : asset_root;
            std::unordered_map<std::string, EditorMetaComponent> metadata;
            EditorCameraPersistState pending_view = out_view_state ? *out_view_state : EditorCameraPersistState{};
            Render::PipelineGraph draft;
            const bool has_draft = doc.contains("editor") && doc["editor"].contains("pipeline_draft") &&
                                   !(doc.contains("render") && doc["render"].contains("pipeline_graph"));
            // Finish fallible checks while the current world, scripts and project mount are intact.
            try
            {
                if (!validateDocument(doc, root, error)) return false;
                if (doc.contains("editor") && doc["editor"].is_object())
                {
                    const auto &ed = doc["editor"];
                    if (ed.contains("nodes") && ed["nodes"].is_object())
                        for (auto it = ed["nodes"].begin(); it != ed["nodes"].end(); ++it)
                            if (it.value().is_object()) deserializeMetaJson(metadata[it.key()], it.value(), root);
                    if (out_view_state && ed.contains("viewport") && ed["viewport"].is_object())
                    {
                        const Json &vp = ed["viewport"];
                        pending_view.orbit_target = rVec3(vp.value("orbit_target", Json::array()), pending_view.orbit_target);
                        pending_view.orbit_distance = vp.value("orbit_distance", pending_view.orbit_distance);
                        pending_view.orbit_yaw_deg = vp.value("orbit_yaw", pending_view.orbit_yaw_deg);
                        pending_view.orbit_pitch_deg = vp.value("orbit_pitch", pending_view.orbit_pitch_deg);
                        pending_view.fov_deg = vp.value("fov", pending_view.fov_deg);
                        pending_view.orthographic = vp.value("orthographic", pending_view.orthographic);
                        pending_view.ortho_size = vp.value("ortho_size", pending_view.ortho_size);
                        pending_view.canvas2d_pan = rVec2(vp.value("canvas2d_pan", Json::array()), pending_view.canvas2d_pan);
                        pending_view.canvas2d_zoom = vp.value("canvas2d_zoom", pending_view.canvas2d_zoom);
                        pending_view.active_workspace = vp.value("workspace", pending_view.active_workspace);
                    }
                }
                if (has_draft)
                {
                    if (!draft.loadFromJson(doc["editor"]["pipeline_draft"].dump(), error, true)) return false;
                    for (auto &node : draft.nodes())
                        if (!node.asset.empty()) node.asset = resolveAsset(root, node.asset);
                }
            }
            catch (const std::exception &ex)
            {
                if (error) *error = ex.what();
                return false;
            }
            Scene::LoadResult loaded = Scene::loadFromText(engine, json_text, root, "editor_scene", [&] {
                // Wait for the runtime's component, hierarchy and material checks too.
                if (before_replace) before_replace();
                // Document restore (including undo) must not rewind UID allocation.
                const uint64_t last_uid = uids.current();
                SceneTemplates::resetSceneClean(engine, uids);
                uids.reset(last_uid);
                // Relative script assets prefer the mounted package over the project.
                if (!engine.packageRoot().empty() && !ResourceIO::samePhysicalFile(root, engine.packageRoot()))
                    engine.unloadAssetPackage();
            });
            if (!loaded.ok)
            {
                if (error) *error = loaded.error;
                return false;
            }

            ECS::World &world = engine.world();
            if (has_draft && !engine.render().settings().use_pipeline_graph) engine.render().pipelineGraph() = std::move(draft);
            // Remove synthetic runtime motion helper if re-importing an exported `.gpkg` scene
            if (ECS::Entity helper = world.findEntity("__EditorMotionDriver"); helper.valid())
                world.destroyEntity(helper);

            if (doc.contains("name") && doc["name"].is_string() && out_scene_name)
                *out_scene_name = doc["name"].get<std::string>();

            if (doc.contains("editor") && doc["editor"].is_object())
            {
                if (!metadata.empty())
                {
                    for (ECS::Entity e : world.entities())
                    {
                        const std::string ename = world.entityName(e);
                        const auto it = metadata.find(ename);
                        if (it == metadata.end()) continue;
                        auto meta = it->second;
                        if (meta.uid == 0) meta.uid = uids.next();
                        else uids.bumpAtLeast(meta.uid);
                        world.addComponent<EditorMetaComponent>(e, meta);

                        const auto &node = doc["editor"]["nodes"][ename];
                        if (auto *capture = world.getComponent<ECS::CameraCaptureComponent>(e);
                            capture && node.contains("capture_enabled") && node["capture_enabled"].is_boolean())
                            capture->enabled = node["capture_enabled"].get<bool>();
                        if (node.contains("world2d_visible"))
                        {
                            const auto &v = node["world2d_visible"];
                            if (auto *m = world.getComponent<ECS::TileMapComponent>(e)) m->visible = v.value("tilemap", m->visible);
                            if (auto *b = world.getComponent<ECS::Body2DComponent>(e)) b->visible = v.value("physics2d", b->visible);
                            if (auto *c = world.getComponent<ECS::Camera2DComponent>(e)) c->active = v.value("camera2d", c->active);
                            if (auto *u = world.getComponent<ECS::UILayoutComponent>(e)) u->visible = v.value("ui_layout", u->visible);
                        }
                        if (node.contains("media_visible"))
                        {
                            const auto &local = node["media_visible"];
                            if (auto *gs = world.getComponent<ECS::GaussianSplatComponent>(e);
                                gs && local.contains("gaussian_splat") && local["gaussian_splat"].is_boolean())
                                gs->visible = local["gaussian_splat"].get<bool>();
                            if (auto *sp = world.getComponent<ECS::SpriteAnimationComponent>(e);
                                sp && local.contains("sprite") && local["sprite"].is_boolean())
                                sp->visible = local["sprite"].get<bool>();
                            if (auto *vid = world.getComponent<ECS::VideoComponent>(e);
                                vid && local.contains("video") && local["video"].is_boolean())
                                vid->visible = local["video"].get<bool>();
                        }

                        // Strip runtime-baked 2D fallback components while editing in 2D Canvas
                        if (isNodeKind2D(meta.kind))
                        {
                            if (meta.kind == EditorNodeKind::Label2D)
                                world.removeComponent<ECS::TextComponent>(e);
                            else if ((meta.kind == EditorNodeKind::Sprite2D || meta.kind == EditorNodeKind::ColorRect2D) &&
                                     node.contains("baked_sprite") && node["baked_sprite"] == true)
                                world.removeComponent<ECS::SpriteAnimationComponent>(e);
                        }
                    }
                }
                if (out_view_state) *out_view_state = pending_view;
            }
            else if (out_view_state)
            {
                // When opening a plain engine/AI `.scene.json`, adopt its CameraController framing!
                world.each<ECS::CameraControllerComponent>([&](ECS::Entity, ECS::CameraControllerComponent &ctrl) {
                    out_view_state->orbit_target = ctrl.orbit_target;
                    out_view_state->orbit_distance = ctrl.orbit_distance;
                    out_view_state->orbit_yaw_deg = ctrl.orbit_yaw_degrees;
                    out_view_state->orbit_pitch_deg = ctrl.orbit_pitch_degrees;
                });
            }

            // Only primitives need a default editable material. An unoverridden
            // imported mesh already has a material binding per submesh.
            ensureWorldEditorMeta(world, uids);
            for (ECS::Entity e : world.entities())
            {
                const auto *mc = world.getComponent<ECS::MeshComponent>(e);
                if (mc && mc->source_kind != "model" &&
                    (mc->material_overrides.empty() || mc->material_overrides[0] < 0))
                    makeEntityMaterialUnique(engine, e);
            }
            syncAllVisibility(world);
            return true;
        }

        bool SceneIoBridge::loadSceneFromFile(Engine &engine,
                                              const std::string &file_path,
                                              const std::string &asset_root,
                                              UidGenerator &uids,
                                              std::string *out_scene_name,
                                              EditorCameraPersistState *out_view_state,
                                              std::string *error,
                                              const std::function<void()> &before_replace)
        {
            std::string text;
            if (!ResourceIO::readFileText(file_path, text))
            {
                if (error) *error = "Cannot read scene file: " + file_path;
                return false;
            }
            return loadSceneFromText(engine, text, asset_root, uids, out_scene_name, out_view_state, error, before_replace);
        }

        std::string SceneIoBridge::serializeEntitySubtree(Engine &engine, ECS::Entity root, const std::string &asset_root)
        {
            ECS::World &world = engine.world();
            if (!root.valid() || !world.isAlive(root)) return "{}";

            Json arr = Json::array();
            std::function<void(ECS::Entity, int)> collect = [&](ECS::Entity e, int parent_idx) {
                const int my_idx = (int)arr.size();
                Json item;
                item["name"] = world.entityName(e);
                item["parent_idx"] = parent_idx;
                if (parent_idx < 0)
                {
                    ECS::Entity ext_parent = world.parentOf(e);
                    item["external_parent_uid"] = uidOf(world, ext_parent);
                }
                if (const auto *t = world.getComponent<ECS::TransformComponent>(e))
                {
                    item["transform"] = {
                        {"pos", jVec3(t->position)},
                        {"rot", jQuat(t->rotation)},
                        {"scale", jVec3(t->scale)},
                    };
                }
                if (const auto *m = metaOf(world, e))
                    item["meta"] = serializeMetaJson(*m, asset_root);

                Json comps = Json::object();
                for (const auto &desc : allComponentDescriptors())
                {
                    if (desc.has(engine, e))
                        comps[desc.id] = desc.capture_json(engine, e);
                }
                item["components"] = std::move(comps);
                arr.push_back(std::move(item));

                for (ECS::Entity ch : world.childrenOf(e))
                    collect(ch, my_idx);
            };
            collect(root, -1);
            return Json{{"nodes", std::move(arr)}}.dump();
        }

        ECS::Entity SceneIoBridge::instantiateEntitySubtree(Engine &engine,
                                                            const std::string &subtree_json,
                                                            const std::string &asset_root,
                                                            UidGenerator &uids,
                                                            bool preserve_exact_uids)
        {
            Json root_doc = Json::parse(subtree_json, nullptr, false);
            if (root_doc.is_discarded() || !root_doc.contains("nodes") || !root_doc["nodes"].is_array())
                return ECS::nullEntity();

            ECS::World &world = engine.world();
            std::vector<ECS::Entity> spawned;
            const Json &arr = root_doc["nodes"];
            spawned.reserve(arr.size());

            for (size_t i = 0; i < arr.size(); ++i)
            {
                const Json &item = arr[i];
                const std::string base_name = item.value("name", std::string("Node"));
                const std::string final_name = preserve_exact_uids
                                                   ? makeUniqueEntityName(world, base_name)
                                                   : makeUniqueEntityName(world, base_name + "_Copy");
                ECS::Entity e = world.createEntity(final_name);

                ECS::TransformComponent tr;
                if (item.contains("transform") && item["transform"].is_object())
                {
                    const Json &tj = item["transform"];
                    tr.position = rVec3(tj.value("pos", Json::array()), tr.position);
                    tr.rotation = rQuat(tj.value("rot", Json::array()), tr.rotation);
                    tr.scale = rVec3(tj.value("scale", Json::array()), tr.scale);
                    if (!preserve_exact_uids && i == 0)
                        tr.position += Math::Vec3(0.35f, 0.0f, 0.35f);
                    tr.local_dirty = true;
                }
                world.addComponent<ECS::TransformComponent>(e, tr);

                EditorMetaComponent meta;
                if (item.contains("meta") && item["meta"].is_object())
                    deserializeMetaJson(meta, item["meta"], asset_root);
                if (!preserve_exact_uids || meta.uid == 0 || findEntityByUid(world, meta.uid).valid())
                {
                    meta.uid = uids.next();
                }
                else
                {
                    uids.bumpAtLeast(meta.uid);
                }
                world.addComponent<EditorMetaComponent>(e, meta);

                if (item.contains("components") && item["components"].is_object())
                {
                    const Json &comps = item["components"];
                    for (const auto &desc : allComponentDescriptors())
                    {
                        if (!comps.contains(desc.id)) continue;
                        Json cj = comps[desc.id];
                        // Duplicated mesh nodes get their own material copy so editing the clone won't mutate original
                        if (!preserve_exact_uids && desc.id == "mesh" && cj.contains("material") && cj["material"].is_object())
                            cj["material"]["name"] = final_name + "_Mat";
                        desc.restore_json(engine, e, cj);
                    }
                }
                if (!preserve_exact_uids && i == 0)
                {
                    // Offset the duplicate once, in the same space the viewport edits.
                    auto *sprite = world.getComponent<ECS::SpriteAnimationComponent>(e);
                    auto *video = world.getComponent<ECS::VideoComponent>(e);
                    const Math::Vec3 offset(24.0f, 24.0f, 0.0f);
                    if (sprite && sprite->screen_space) sprite->screen_position += offset;
                    if (video && video->screen_space) video->screen_position += offset;
                    if (auto *m = world.getComponent<ECS::TileMapComponent>(e)) m->position += Math::Vec2(24);
                    if (auto *b = world.getComponent<ECS::Body2DComponent>(e)) b->position += Math::Vec2(24);
                    if (auto *c = world.getComponent<ECS::Camera2DComponent>(e)) c->center += Math::Vec2(24);
                    if (auto *u = world.getComponent<ECS::UILayoutComponent>(e)) u->offset += Math::Vec2(24);
                    if (isNodeKind2D(meta.kind) && !sprite && !video)
                        metaOf(world, e)->canvas_pos += Math::Vec2(offset.x, offset.y);
                }
                spawned.push_back(e);
            }

            for (size_t i = 0; i < arr.size(); ++i)
            {
                const int pidx = arr[i].value("parent_idx", -1);
                if (pidx >= 0 && (size_t)pidx < spawned.size())
                    world.setParent(spawned[i], spawned[(size_t)pidx]);
                else if (i == 0)
                {
                    const uint64_t ext_puid = arr[i].value("external_parent_uid", (uint64_t)0);
                    if (ECS::Entity ext_p = findEntityByUid(world, ext_puid); ext_p.valid())
                        world.setParent(spawned[i], ext_p);
                }
            }

            if (!spawned.empty())
                syncVisibilityRecursive(world, spawned[0]);
            return spawned.empty() ? ECS::nullEntity() : spawned[0];
        }

    } // namespace Editor
} // namespace Genesis
