/*
 * Genesis Render - JSON scene loader implementation
 */
#include "scene/scene_loader.hpp"
#include "scene/world_2d_json.hpp"
#include "scene/terrain_json.hpp"
#include "scene/ui_layout_json.hpp"
#include "scene/vision_json.hpp"
#include "scene/nav_json.hpp"
#include "scene/prefab.hpp"
#include "navigation/bt_components.hpp"
#include "navigation/navigation_system.hpp"

#include "animation/animation_system.hpp"
#include "animation/animation_io.hpp"
#include "animation/skeleton.hpp"
#include "scene/skeleton_json.hpp"
#include "scene/gaussian_splat_json.hpp"
#include "engine/engine.hpp"
#include "audio/audio.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "particles/particle_system.hpp"
#include "physics/physics.hpp"
#include "reflection/engine_bindings.hpp"
#include "renderer/render_system.hpp"
#include "renderer/material_graph.hpp"
#include "scene/surface_fx_json.hpp"
#include "resource/procedural_mesh.hpp"
#include "resource/resource_types.hpp"

#include "external/json.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <unordered_map>
#include <unordered_set>

namespace Genesis
{
    namespace Scene
    {
        using Json = nlohmann::json;

        namespace
        {
            std::string lower(std::string s)
            {
                for (char &c : s) c = (char)std::tolower((unsigned char)c);
                return s;
            }

            bool fileExists(const std::string &path) { return ResourceIO::fileExists(path); }

            std::string resolve(const std::string &root, const std::string &path)
            {
                if (path.empty()) return path;
                if (path.rfind("res://", 0) == 0) return ResourceIO::joinPath(root, path.substr(6));
                if (path[0] == '/' || (path.size() > 1 && path[1] == ':')) return path;
                return ResourceIO::joinPath(root, path);
            }

            float f(const Json &j, const char *key, float fallback)
            {
                return j.contains(key) && j[key].is_number() ? j[key].get<float>() : fallback;
            }

            bool b(const Json &j, const char *key, bool fallback)
            {
                return j.contains(key) && j[key].is_boolean() ? j[key].get<bool>() : fallback;
            }

            std::string s(const Json &j, const char *key, const std::string &fallback = "")
            {
                return j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : fallback;
            }

            template <typename T>
            T mediaInteger(const Json &j, const char *key, T fallback = 0)
            {
                if (!j.contains(key) || !j[key].is_number()) return fallback;
                return static_cast<T>(std::clamp(j[key].get<double>(), double(std::numeric_limits<T>::lowest()),
                                                 double(std::numeric_limits<T>::max())));
            }

            uint32_t mediaInitialFrame(const Json &j)
            {
                const auto frame = mediaInteger<uint32_t>(j, "frame");
                return mediaInteger(j, "initial_frame", mediaInteger(j, "frame_id", frame));
            }

            Json::const_iterator mediaComponent(const Json &components, std::initializer_list<const char *> keys,
                                                bool allow_path = false)
            {
                for (const auto *key : keys)
                {
                    const auto it = components.find(key);
                    if (it != components.end() && (it->is_object() || (allow_path && it->is_string()))) return it;
                }
                return components.end();
            }

            struct MediaComponents
            {
                Json::const_iterator sprite, video;
                bool sequence_alias;
            };

            // Validation and loading must agree on which alias wins.
            MediaComponents selectMedia(const Json &c)
            {
                auto sprite = mediaComponent(c, {"sprite", "frame_animation", "sequence_frame",
                                                 "sprite_animation", "sequence_frame_animation"});
                const bool sequence_alias = sprite == c.end();
                if (sequence_alias) sprite = mediaComponent(c, {"sequence", "sequence_animation"}, true);
                return {sprite, mediaComponent(c, {"video", "video_player"}, true), sequence_alias};
            }

            // Both media types take one width, not [width, height]. An omitted
            // size may use the legacy width alias or the component default.
            Json::const_iterator mediaWidth(const Json &j)
            {
                const auto size = j.find("size");
                return size != j.end() ? size : j.find("width");
            }

            bool validateComponents(const Json &document, const std::string &scene, std::string &error)
            {
                if (!validateEntityHierarchy(document, &error))
                {
                    error = scene + ": " + error;
                    return false;
                }
                if (document.contains("physics") && document["physics"].is_object() &&
                    document["physics"].contains("backend") && document["physics"]["backend"] != "builtin" &&
                    document["physics"]["backend"] != "jolt")
                {
                    error = scene + ": physics.backend must be builtin or jolt";
                    return false;
                }
                const auto entities = document.find("entities");
                if (entities == document.end() || !entities->is_array()) return true;
                for (size_t i = 0; i < entities->size(); ++i)
                {
                    const auto &node = (*entities)[i];
                    auto checkPrefab = [&](const Json &pj, const char *where) -> bool {
                        if (!pj.is_object() || !pj.contains("source") || !pj["source"].is_string() ||
                            pj["source"].get<std::string>().empty())
                        {
                            error = scene + ": entities[" + std::to_string(i) + "]." + where +
                                    ": prefab requires a non-empty string source";
                            return false;
                        }
                        if (pj.contains("overrides") && !pj["overrides"].is_object())
                        {
                            error = scene + ": entities[" + std::to_string(i) + "]." + where +
                                    ": prefab overrides must be an object";
                            return false;
                        }
                        return true;
                    };
                    if (node.contains("prefab") && !checkPrefab(node["prefab"], "prefab")) return false;
                    const auto c = node.find("components");
                    if (c == node.end() || !c->is_object()) continue;
                    try
                    {
                        if (c->contains("gaussian_splat") || c->contains("gaussian"))
                            (void)c->at(c->contains("gaussian_splat") ? "gaussian_splat" : "gaussian").get<ECS::GaussianSplatComponent>();
                        if (c->contains("terrain3d")) (void)c->at("terrain3d").get<ECS::Terrain3DComponent>();
                        if (c->contains("tilemap")) (void)c->at("tilemap").get<ECS::TileMapComponent>();
                        if (c->contains("camera2d")) (void)c->at("camera2d").get<ECS::Camera2DComponent>();
                        if (c->contains("physics2d")) (void)c->at("physics2d").get<ECS::Body2DComponent>();
                        if (c->contains("ui_layout")) (void)c->at("ui_layout").get<ECS::UILayoutComponent>();
                        if (c->contains("ui_widget")) (void)c->at("ui_widget").get<ECS::UIWidgetComponent>();
                        if (c->contains("trail_renderer") && c->at("trail_renderer").is_object())
                        {
                            ECS::TrailRendererComponent tr_check;
                            std::string tr_err;
                            if (!Particles::loadTrailConfig(c->at("trail_renderer").dump(), tr_check, &tr_err))
                                throw std::runtime_error("trail_renderer: " + tr_err);
                        }
                        if (c->contains("animation_tree") && c->at("animation_tree").is_object())
                        {
                            const Json &atj = c->at("animation_tree");
                            if (atj.contains("graph") && !atj["graph"].is_string())
                                throw std::runtime_error("animation_tree.graph must be a string");
                            if (atj.contains("root") && atj["root"].is_object())
                            {
                                Json normalized = atj;
                                if (!normalized.contains("version")) normalized["version"] = 1;
                                if (!normalized.contains("kind")) normalized["kind"] = "Genesis.AnimationTree";
                                Animation::AnimationTree check_tree;
                                std::string at_err;
                                if (!Animation::treeFromJson(normalized.dump(), check_tree, &at_err))
                                    throw std::runtime_error("animation_tree: " + at_err);
                            }
                        }
                        if (c->contains("nav_mesh")) (void)c->at("nav_mesh").get<ECS::NavMeshVolumeComponent>();
                        if (c->contains("nav_obstacle")) (void)c->at("nav_obstacle").get<ECS::NavObstacleComponent>();
                        if (c->contains("nav_agent")) (void)c->at("nav_agent").get<ECS::NavAgentComponent>();
                        if (c->contains("behavior_tree") && c->at("behavior_tree").is_object())
                        {
                            const Json &btj = c->at("behavior_tree");
                            if (btj.contains("tree") && !btj["tree"].is_string())
                                throw std::runtime_error("behavior_tree.tree must be a string");
                            if (btj.contains("root") && btj["root"].is_object())
                            {
                                Json norm = btj;
                                if (!norm.contains("version")) norm["version"] = 1;
                                if (!norm.contains("kind")) norm["kind"] = "Genesis.BehaviorTree";
                                Navigation::BehaviorTree chk;
                                std::string bt_err;
                                if (!Navigation::btFromJson(norm.dump(), chk, &bt_err))
                                    throw std::runtime_error("behavior_tree: " + bt_err);
                            }
                        }
                        VisionJson::validate(*c);
                    }
                    catch (const std::exception &ex)
                    {
                        error = scene + ": entities[" + std::to_string(i) + "].components: " + ex.what();
                        return false;
                    }
                    if (c->contains("prefab") && !checkPrefab(c->at("prefab"), "components.prefab")) return false;
                    const auto selected = selectMedia(*c);
                    for (const auto &media : {selected.sprite, selected.video})
                    {
                        if (media == c->end()) continue;
                        const auto width = mediaWidth(*media);
                        if (width == media->end()) continue;
                        if (width->is_number() && std::abs(width->get<double>()) <= std::numeric_limits<float>::max())
                            continue;
                        error = scene + ": entities[" + std::to_string(i) + "].components." + media.key() + "." +
                                width.key() + " ('" + s(node, "name", "Entity") +
                                "'): expected a single numeric width (float), not [width, height]; got " +
                                (width->is_number() ? "a number outside float range" : width->type_name());
                        return false;
                    }
                }
                return true;
            }

            bool numericArray(const Json &a, size_t count)
            {
                return a.is_array() && std::all_of(a.begin(), a.begin() + std::min(a.size(), count),
                                                    [](const Json &v) { return v.is_number(); });
            }

            Math::Vec2 vec2(const Json &j, const char *key, const Math::Vec2 &fallback = Math::Vec2(0.0f))
            {
                if (!j.contains(key) || !numericArray(j[key], 2) || j[key].size() < 2) return fallback;
                return Math::Vec2(j[key][0].get<float>(), j[key][1].get<float>());
            }

            Math::Vec3 vec3(const Json &j, const char *key, const Math::Vec3 &fallback = Math::Vec3(0.0f))
            {
                if (!j.contains(key) || !numericArray(j[key], 3)) return fallback;
                const Json &a = j[key];
                if (a.size() == 1) return Math::Vec3(a[0].get<float>());
                if (a.size() >= 3) return Math::Vec3(a[0].get<float>(), a[1].get<float>(), a[2].get<float>());
                if (a.size() == 2) return Math::Vec3(a[0].get<float>(), a[1].get<float>(), 0.0f);
                return fallback;
            }

            Math::Color color(const Json &j, const char *key, const Math::Color &fallback = Math::Color(1, 1, 1, 1))
            {
                if (!j.contains(key) || !numericArray(j[key], 4)) return fallback;
                const Json &a = j[key];
                if (a.size() < 3) return fallback;
                return Math::Color(a[0].get<float>(), a[1].get<float>(), a[2].get<float>(),
                                   a.size() > 3 ? a[3].get<float>() : 1.0f);
            }

            Math::Quat quat(const Json &j, const char *key)
            {
                if (!j.contains(key) || !numericArray(j[key], 4) || j[key].size() < 4) return Math::Quat::identity();
                const Json &a = j[key];
                return Math::Quat(a[0].get<float>(), a[1].get<float>(), a[2].get<float>(), a[3].get<float>()).normalized();
            }

            Render::MaterialShading shadingFrom(const std::string &name)
            {
                const std::string v = lower(name);
                if (v == "cook_torrance" || v == "cooktorrance" || v == "pbr") return Render::MaterialShading::CookTorrance;
                if (v == "blinn_phong" || v == "blinnphong" || v == "blinn") return Render::MaterialShading::BlinnPhong;
                if (v == "unlit") return Render::MaterialShading::Unlit;
                if (v == "surface_fx") return Render::MaterialShading::SurfaceFx;
                if (v == "subsurface" || v == "sss" || v == "skin" || v == "wax")
                    return Render::MaterialShading::Subsurface;
                if (v == "cloth" || v == "fabric" || v == "velvet" || v == "sheen")
                    return Render::MaterialShading::Cloth;
                if (v == "lit") return Render::MaterialShading::CookTorrance;
                return Render::MaterialShading::Default;
            }

            Render::MaterialBlend blendFrom(const std::string &name)
            {
                const std::string v = lower(name);
                if (v == "masked") return Render::MaterialBlend::Masked;
                if (v == "transparent" || v == "blend") return Render::MaterialBlend::Transparent;
                if (v == "additive") return Render::MaterialBlend::Additive;
                return Render::MaterialBlend::Opaque;
            }

            Render::MaterialCull cullFrom(const std::string &name)
            {
                const std::string v = lower(name);
                if (v == "front") return Render::MaterialCull::Front;
                if (v == "none") return Render::MaterialCull::None;
                return Render::MaterialCull::Back;
            }

            ECS::BodyType bodyTypeFrom(const std::string &name)
            {
                const std::string v = lower(name);
                if (v == "static") return ECS::BodyType::Static;
                if (v == "kinematic") return ECS::BodyType::Kinematic;
                return ECS::BodyType::Dynamic;
            }

            ECS::ColliderShape shapeFrom(const std::string &name)
            {
                const std::string v = lower(name);
                if (v == "sphere") return ECS::ColliderShape::Sphere;
                if (v == "plane") return ECS::ColliderShape::Plane;
                if (v == "capsule") return ECS::ColliderShape::Capsule;
                return ECS::ColliderShape::Box;
            }

            std::string canonicalMeshKind(const std::string &raw)
            {
                const std::string k = lower(raw);
                if (k == "sphere" || k == "ball" || k == "orb") return "sphere";
                if (k == "plane" || k == "floor" || k == "ground" || k == "quad") return "plane";
                if (k == "torus" || k == "ring" || k == "donut") return "torus";
                if (k == "cylinder" || k == "pillar" || k == "column") return "cylinder";
                if (k == "capsule") return "capsule";
                if (k == "box" || k == "cube" || k == "cone" || k == "pyramid")
                {
                    return "box";
                }
                return k;
            }

            Reflect::MeshAssetPtr makeMesh(Render::RenderSystem &render, const Json &mesh,
                                           std::unordered_map<std::string, Reflect::MeshAssetPtr> &mesh_cache)
            {
                (void)render;
                std::string kind;
                float size = 1.0f;
                int detail = 32;
                if (mesh.is_string())
                {
                    kind = canonicalMeshKind(mesh.get<std::string>());
                }
                else if (mesh.is_object())
                {
                    kind = canonicalMeshKind(s(mesh, "kind", "box"));
                    size = f(mesh, "size", 1.0f);
                    detail = (int)f(mesh, "detail", 32);
                }
                else
                {
                    return nullptr;
                }
                char key_buf[128];
                std::snprintf(key_buf, sizeof(key_buf), "proc:%s:%.5f:%d", kind.c_str(), size, detail);
                auto it = mesh_cache.find(key_buf);
                if (it != mesh_cache.end()) return it->second;
                Reflect::MeshAssetPtr created = Reflect::createMeshAsset(kind, size, detail);
                if (created) mesh_cache.emplace(key_buf, created);
                return created;
            }

            Particles::ParticlePreset particlePresetFrom(const std::string &name)
            {
                Particles::ParticlePreset preset = Particles::ParticlePreset::Fountain;
                Particles::parseParticlePreset(name, preset);
                return preset;
            }

            ECS::EmissionShape emissionShapeFrom(const std::string &name, ECS::EmissionShape fallback)
            {
                const std::string v = lower(name);
                if (v == "point") return ECS::EmissionShape::Point;
                if (v == "sphere") return ECS::EmissionShape::Sphere;
                if (v == "sphere_surface" || v == "spheresurface") return ECS::EmissionShape::SphereSurface;
                if (v == "box") return ECS::EmissionShape::Box;
                if (v == "cone") return ECS::EmissionShape::Cone;
                if (v == "ring" || v == "circle") return ECS::EmissionShape::Ring;
                return fallback;
            }

            // Applies the common transform / mesh / material / component data.
            ECS::Entity buildEntity(Engine &engine, const Json &node, const std::string &root,
                                    std::unordered_map<std::string, ECS::Entity> &by_name,
                                    std::unordered_map<std::string, Reflect::MeshAssetPtr> &mesh_cache,
                                    LoadResult &result)
            {
                ECS::World &world = engine.world();
                Render::RenderScene &scene = engine.render().scene();
                const std::string name = s(node, "name", "Entity");
                ECS::Entity entity = world.createEntity(name);

                // ---- transform -------------------------------------------
                ECS::TransformComponent transform;
                if (node.contains("transform") && node["transform"].is_object())
                {
                    const Json &t = node["transform"];
                    transform.position = vec3(t, "position");
                    transform.scale = vec3(t, "scale", Math::Vec3(1.0f));
                    if (t.contains("rotation")) transform.rotation = quat(t, "rotation");
                    if (t.contains("euler") && numericArray(t["euler"], 3) && t["euler"].size() >= 3)
                        transform.setEulerDegrees(t["euler"][0].get<float>(), t["euler"][1].get<float>(),
                                                  t["euler"][2].get<float>());
                }

                // ---- mesh + material ------------------------------------
                Reflect::MeshAssetPtr mesh;
                std::string relative_model_path;
                bool loaded_external_model = false;
                const Json *mesh_spec = nullptr;
                if (node.contains("mesh"))
                    mesh_spec = &node["mesh"];
                else if (node.contains("model") && node["model"].is_string())
                    mesh_spec = &node;
                else if (node.contains("components") && node["components"].is_object() &&
                         node["components"].contains("mesh"))
                    mesh_spec = &node["components"]["mesh"];

                if (mesh_spec)
                {
                    if (mesh_spec->is_object() && mesh_spec->contains("model"))
                    {
                        relative_model_path = s(*mesh_spec, "model");
                        const auto fallback = s(*mesh_spec, "fallback_model");
                        if (!fallback.empty() && !fileExists(resolve(root, relative_model_path)))
                        {
                            GEN_LOG_WARN("[Scene] '%s' missing, using '%s'", relative_model_path.c_str(), fallback.c_str());
                            relative_model_path = fallback;
                        }
                        const std::string path = resolve(root, relative_model_path);
                        const std::string model_key = "model:" + path;
                        auto mit = mesh_cache.find(model_key);
                        if (mit != mesh_cache.end())
                        {
                            mesh = mit->second;
                        }
                        else
                        {
                            mesh = Reflect::loadMeshAsset(path);
                            if (mesh) mesh_cache.emplace(model_key, mesh);
                        }
                        loaded_external_model = (mesh != nullptr);
                        if (!mesh) GEN_LOG_WARN("[Scene] cannot load model '%s'", path.c_str());
                        if (mesh && mesh->model && mesh->model->bounds.valid)
                        {
                            const Json &mj = *mesh_spec;
                            const Math::Vec3 ext = mesh->model->bounds.maxPoint - mesh->model->bounds.minPoint;
                            const float max_ext = std::max(ext.x, std::max(ext.y, ext.z));
                            const float target_size = f(mj, "auto_normalize_size",
                                                        f(node, "auto_normalize_size", 0.0f));
                            if (target_size > 0.0f && max_ext > 1e-4f)
                            {
                                const float norm_scale = target_size / max_ext;
                                transform.scale = transform.scale * norm_scale;
                            }
                            const bool align_gnd = mj.contains("ground_align")
                                                       ? b(mj, "ground_align", target_size > 0.0f)
                                                       : b(node, "ground_align", target_size > 0.0f);
                            if (align_gnd)
                            {
                                // Align the placed bounds in parent space. A raw local offset moves
                                // an off-centre model sideways when it is turned to face the player.
                                const auto placed = mesh->model->bounds.transformed(
                                    Math::Mat4::compose(Math::Vec3(0.0f), transform.rotation, transform.scale));
                                const auto center = placed.center();
                                transform.position -= Math::Vec3(center.x, placed.minPoint.y, center.z);
                            }
                        }
                    }
                    else
                    {
                        mesh = makeMesh(engine.render(), *mesh_spec, mesh_cache);
                    }
                }
                transform.local_dirty = true;
                world.addComponent<ECS::TransformComponent>(entity, transform);

                Render::MaterialPtr material;
                if (node.contains("material") && node["material"].is_string())
                    material = scene.findMaterial(node["material"].get<std::string>());
                else if (mesh_spec && mesh_spec->is_object() && mesh_spec->contains("material") &&
                         (*mesh_spec)["material"].is_string())
                    material = scene.findMaterial((*mesh_spec)["material"].get<std::string>());
                if (mesh)
                {
                    Reflect::attachMesh(entity, mesh, material);
                    if (mesh_spec && mesh_spec->is_object())
                        if (auto *mc = world.getComponent<ECS::MeshComponent>(entity))
                            mc->visible = b(*mesh_spec, "visible", true);
                    if (loaded_external_model && !relative_model_path.empty())
                    {
                        if (ECS::MeshComponent *mc = world.getComponent<ECS::MeshComponent>(entity))
                        {
                            mc->source_path = s(*mesh_spec, "model");
                            mc->fallback_model = s(*mesh_spec, "fallback_model");
                        }
                    }
                    if (loaded_external_model && mesh->model &&
                        mesh->model->needsPose())
                    {
                        Animation::SkeletonSystem::initializeSkeleton(world, entity);
                        if (engine.hasAnimation()) engine.animation().setupModel(world, entity);
                    }
                }

                // ---- components -----------------------------------------
                if (node.contains("components") && node["components"].is_object())
                {
                    const Json &c = node["components"];
                    if (c.contains("skeleton"))
                        if (auto *skeleton = world.getComponent<ECS::SkeletonComponent>(entity))
                            applySkeletonSettings(*skeleton, c["skeleton"]);
                    if (c.contains("animation_player") && c["animation_player"].is_object())
                    {
                        const Json &apj = c["animation_player"];
                        auto *existing = world.getComponent<ECS::AnimationPlayerComponent>(entity);
                        ECS::AnimationPlayerComponent &ap = existing ? *existing
                            : world.addComponent<ECS::AnimationPlayerComponent>(entity);
                        if (!ap.library) ap.library = std::make_shared<Animation::AnimationLibrary>();
                        ap.enabled = b(apj, "enabled", ap.enabled);
                        ap.auto_play = b(apj, "auto_play", ap.auto_play);
                        ap.apply_root_motion = b(apj, "apply_root_motion", ap.apply_root_motion);
                        ap.player.setSpeed(f(apj, "speed", ap.player.speed()));
                        if (apj.contains("clips") && apj["clips"].is_array())
                        {
                            ap.clip_assets.clear();
                            for (const auto &cj : apj["clips"])
                            {
                                if (!cj.is_string()) continue;
                                const std::string cref = cj.get<std::string>();
                                if (cref.empty()) continue;
                                ap.clip_assets.push_back(cref);
                                std::shared_ptr<Animation::AnimationClip> loaded_clip;
                                std::string cerr;
                                if (Animation::loadClipFromResource(cref, root, loaded_clip, &cerr) && loaded_clip)
                                {
                                    ap.library->remove(loaded_clip->name);
                                    ap.library->add(loaded_clip);
                                }
                                else
                                {
                                    GEN_LOG_WARN("[Scene] entity '%s' animation_player clip '%s': %s",
                                                 name.c_str(), cref.c_str(), cerr.c_str());
                                }
                            }
                        }
                        ap.player.setLibrary(ap.library.get());
                        const std::string init_clip = s(apj, "initial_clip", ap.initial_clip);
                        if (!init_clip.empty()) ap.initial_clip = init_clip;
                        else if (ap.initial_clip.empty() && ap.library->size() > 0)
                            ap.initial_clip = ap.library->names().front();
                        if (ap.auto_play && !ap.initial_clip.empty() && ap.library->contains(ap.initial_clip))
                            ap.player.play(ap.initial_clip);
                        else if (!ap.auto_play)
                            ap.player.stop();
                        ap.initialized = true;
                    }
                    if (c.contains("animation_tree") && c["animation_tree"].is_object())
                    {
                        const Json &atj = c["animation_tree"];
                        ECS::AnimationTreeComponent at;
                        at.enabled = b(atj, "enabled", true);
                        const std::string graph_ref = s(atj, "graph");
                        if (!graph_ref.empty())
                        {
                            std::string at_err;
                            if (Animation::loadTreeFromResource(graph_ref, root, at.tree, &at_err))
                            {
                                at.tree.graph_asset = graph_ref;
                            }
                            else
                            {
                                GEN_LOG_WARN("[Scene] entity '%s' animation_tree graph '%s': %s",
                                             name.c_str(), graph_ref.c_str(), at_err.c_str());
                            }
                        }
                        if (atj.contains("root") && atj["root"].is_object())
                        {
                            Json normalized = atj;
                            if (!normalized.contains("version")) normalized["version"] = 1;
                            if (!normalized.contains("kind")) normalized["kind"] = "Genesis.AnimationTree";
                            std::string at_err;
                            if (!Animation::treeFromJson(normalized.dump(), at.tree, &at_err))
                            {
                                GEN_LOG_WARN("[Scene] entity '%s' animation_tree inline root: %s",
                                             name.c_str(), at_err.c_str());
                            }
                        }
                        if (atj.contains("active") && atj["active"].is_boolean())
                            at.tree.active = atj["active"].get<bool>();
                        if (atj.contains("initial_state") && atj["initial_state"].is_string())
                            at.tree.initial_state = atj["initial_state"].get<std::string>();
                        if (atj.contains("parameters") && atj["parameters"].is_object())
                        {
                            for (auto it = atj["parameters"].begin(); it != atj["parameters"].end(); ++it)
                                if (it.value().is_number())
                                    at.tree.setParameter(it.key(), it.value().get<float>());
                        }
                        if (atj.contains("bool_parameters") && atj["bool_parameters"].is_object())
                        {
                            for (auto it = atj["bool_parameters"].begin(); it != atj["bool_parameters"].end(); ++it)
                                if (it.value().is_boolean())
                                    at.tree.setBool(it.key(), it.value().get<bool>());
                        }
                        if (atj.contains("clip_events") && atj["clip_events"].is_object())
                        {
                            // Inline clip_events override graph asset events for specified clips.
                            Json wrapper = {{"version", 1}, {"kind", "Genesis.AnimationTree"},
                                            {"active", true}, {"clip_events", atj["clip_events"]},
                                            {"root", {{"type", "clip"}, {"clip", "__placeholder"}}}};
                            Animation::AnimationTree ev_tmp;
                            if (Animation::treeFromJson(wrapper.dump(), ev_tmp))
                            {
                                for (const auto &kv : ev_tmp.clipEvents())
                                    at.tree.setClipEvents(kv.first, kv.second);
                            }
                        }
                        auto &added = world.addComponent<ECS::AnimationTreeComponent>(entity, std::move(at));
                        if (auto *ap = world.getComponent<ECS::AnimationPlayerComponent>(entity))
                        {
                            if (ap->library)
                            {
                                added.tree.setLibrary(ap->library.get());
                                if (auto *sm = Animation::findStateMachine(added.tree.root))
                                {
                                    if (!added.tree.initial_state.empty())
                                        sm->start(added.tree.initial_state, *ap->library);
                                    else if (!sm->states.empty())
                                        sm->start(sm->states.front().name, *ap->library);
                                }
                            }
                        }
                    }
                    if (c.contains("gaussian_splat") || c.contains("gaussian"))
                    {
                        auto gs = c.at(c.contains("gaussian_splat") ? "gaussian_splat" : "gaussian").get<ECS::GaussianSplatComponent>();
                        gs.source_path = resolve(root, gs.source_path);
                        if (!root.empty() && !gs.source_path.empty())
                            gs.source_path = std::filesystem::absolute(gs.source_path).lexically_normal().string();
                        world.addComponent<ECS::GaussianSplatComponent>(entity, std::move(gs));
                    }
                    if (c.contains("terrain3d"))
                        world.addComponent<ECS::Terrain3DComponent>(entity, c.at("terrain3d").get<ECS::Terrain3DComponent>());
                    if (c.contains("nav_mesh"))
                    {
                        auto nm = c.at("nav_mesh").get<ECS::NavMeshVolumeComponent>();
                        if (!nm.navmesh_asset.empty())
                        {
                            std::string text;
                            const std::string resolved = resolve(root, nm.navmesh_asset);
                            if (ResourceIO::readFileText(resolved, text) || ResourceIO::readFileText(nm.navmesh_asset, text))
                            {
                                nm.nav_mesh = std::make_shared<Navigation::NavMesh>();
                                if (nm.nav_mesh->fromJson(text)) nm.dirty = false;
                            }
                        }
                        world.addComponent<ECS::NavMeshVolumeComponent>(entity, std::move(nm));
                    }
                    if (c.contains("nav_obstacle"))
                        world.addComponent<ECS::NavObstacleComponent>(entity, c.at("nav_obstacle").get<ECS::NavObstacleComponent>());
                    if (c.contains("nav_agent"))
                        world.addComponent<ECS::NavAgentComponent>(entity, c.at("nav_agent").get<ECS::NavAgentComponent>());
                    if (c.contains("behavior_tree") && c["behavior_tree"].is_object())
                    {
                        const Json &btj = c["behavior_tree"];
                        ECS::BehaviorTreeComponent bt;
                        bt.enabled = b(btj, "enabled", true);
                        bt.active = b(btj, "active", true);
                        bt.tick_interval = std::max(0.0f, f(btj, "tick_interval", 0.0f));
                        const std::string tref = s(btj, "tree");
                        if (!tref.empty())
                        {
                            std::string bt_err;
                            if (Navigation::loadBehaviorTreeFromResource(tref, root, bt.tree, &bt_err))
                                bt.tree_asset = tref;
                            else
                                GEN_LOG_WARN("[Scene] entity '%s' behavior_tree '%s': %s", name.c_str(), tref.c_str(), bt_err.c_str());
                        }
                        if (btj.contains("root") && btj["root"].is_object())
                        {
                            Json norm = btj;
                            if (!norm.contains("version")) norm["version"] = 1;
                            if (!norm.contains("kind")) norm["kind"] = "Genesis.BehaviorTree";
                            std::string bt_err;
                            if (!Navigation::btFromJson(norm.dump(), bt.tree, &bt_err))
                                GEN_LOG_WARN("[Scene] entity '%s' behavior_tree inline root: %s", name.c_str(), bt_err.c_str());
                        }
                        if (btj.contains("blackboard") && btj["blackboard"].is_object())
                        {
                            Json wrapper = {{"version", 1}, {"kind", "Genesis.BehaviorTree"},
                                            {"blackboard", btj["blackboard"]},
                                            {"root", {{"type", "sequence"}, {"name", "tmp"}}}};
                            Navigation::BehaviorTree btmp;
                            if (Navigation::btFromJson(wrapper.dump(), btmp))
                            {
                                for (const auto &kv : btmp.blackboard.values())
                                    bt.tree.blackboard.set(kv.first, kv.second);
                            }
                        }
                        world.addComponent<ECS::BehaviorTreeComponent>(entity, std::move(bt));
                    }
                    if (c.contains("tilemap"))
                    {
                        auto &map = world.addComponent<ECS::TileMapComponent>(entity);
                        c.at("tilemap").get_to(map);
                        map.texture = resolve(root, map.texture);
                    }
                    if (c.contains("physics2d"))
                    {
                        auto &body = world.addComponent<ECS::Body2DComponent>(entity);
                        c.at("physics2d").get_to(body);
                        body.texture = resolve(root, body.texture);
                        ++result.physics_bodies;
                    }
                    if (c.contains("camera2d"))
                        world.addComponent<ECS::Camera2DComponent>(entity, c.at("camera2d").get<ECS::Camera2DComponent>());
                    VisionJson::visit(c, [&](auto component) {
                        world.addComponent<decltype(component)>(entity, std::move(component));
                    });
                    if (c.contains("ui_layout"))
                        world.addComponent<ECS::UILayoutComponent>(entity, c.at("ui_layout").get<ECS::UILayoutComponent>());
                    if (c.contains("ui_widget"))
                    {
                        auto &widget = world.addComponent<ECS::UIWidgetComponent>(entity);
                        c.at("ui_widget").get_to(widget);
                        widget.texture = resolve(root, widget.texture);
                    }
                    if (c.contains("camera") && c["camera"].is_object())
                    {
                        const Json &j = c["camera"];
                        ECS::CameraComponent cam;
                        cam.fov_degrees = f(j, "fov", cam.fov_degrees);
                        cam.near_plane = f(j, "near", cam.near_plane);
                        cam.far_plane = f(j, "far", cam.far_plane);
                        cam.orthographic = b(j, "orthographic", cam.orthographic);
                        cam.ortho_size = f(j, "ortho_size", cam.ortho_size);
                        cam.active = b(j, "active", cam.active);
                        cam.clear_color = color(j, "clear_color", cam.clear_color);
                        world.addComponent<ECS::CameraComponent>(entity, cam);
                    }
                    if (c.contains("controller") && c["controller"].is_object())
                    {
                        const Json &j = c["controller"];
                        ECS::CameraControllerComponent ctrl;
                        const std::string mode = lower(s(j, "mode", "orbit"));
                        ctrl.mode = mode == "fly" ? ECS::CameraControllerComponent::Mode::Fly
                                   : mode == "none" ? ECS::CameraControllerComponent::Mode::None
                                                    : ECS::CameraControllerComponent::Mode::Orbit;
                        ctrl.orbit_target = vec3(j, "target", ctrl.orbit_target);
                        ctrl.orbit_distance = f(j, "distance", ctrl.orbit_distance);
                        ctrl.orbit_yaw_degrees = f(j, "yaw", ctrl.orbit_yaw_degrees);
                        ctrl.orbit_pitch_degrees = f(j, "pitch", ctrl.orbit_pitch_degrees);
                        ctrl.move_speed = f(j, "move_speed", ctrl.move_speed);
                        world.addComponent<ECS::CameraControllerComponent>(entity, ctrl);
                    }
                    if (c.contains("light") && c["light"].is_object())
                    {
                        const Json &j = c["light"];
                        ECS::LightComponent light;
                        const std::string type = lower(s(j, "type", "directional"));
                        light.type = type == "point" ? ECS::LightType::Point
                                     : type == "spot" ? ECS::LightType::Spot
                                                      : ECS::LightType::Directional;
                        light.color = color(j, "color", light.color);
                        light.intensity = f(j, "intensity", light.intensity);
                        light.range = f(j, "range", light.range);
                        light.spot_inner_degrees = f(j, "inner_angle", light.spot_inner_degrees);
                        light.spot_outer_degrees = f(j, "outer_angle", light.spot_outer_degrees);
                        light.cast_shadow = b(j, "cast_shadow", light.cast_shadow);
                        light.active = b(j, "active", true);
                        world.addComponent<ECS::LightComponent>(entity, light);
                    }
                    if (c.contains("environment") && c["environment"].is_object())
                    {
                        const Json &j = c["environment"];
                        ECS::EnvironmentComponent env;
                        const std::string hdr = s(j, "hdr");
                        if (!hdr.empty())
                        {
                            const std::string full = resolve(root, hdr);
                            env.hdr_equirect_path = fileExists(full) ? full : "";
                        }
                        env.env_intensity = f(j, "intensity", env.env_intensity);
                        env.env_rotation_degrees = f(j, "rotation", env.env_rotation_degrees);
                        env.show_skybox = b(j, "skybox", true);
                        env.use_ibl = b(j, "ibl", true);
                        env.ibl_dirty = true;
                        world.addComponent<ECS::EnvironmentComponent>(entity, env);
                    }
                    if (c.contains("rigidbody") && c["rigidbody"].is_object())
                    {
                        const Json &j = c["rigidbody"];
                        ECS::RigidBodyComponent rb;
                        rb.type = bodyTypeFrom(s(j, "type", "dynamic"));
                        rb.mass = f(j, "mass", rb.mass);
                        rb.restitution = f(j, "restitution", rb.restitution);
                        rb.friction = f(j, "friction", rb.friction);
                        rb.linear_damping = f(j, "linear_damping", rb.linear_damping);
                        rb.angular_damping = f(j, "angular_damping", rb.angular_damping);
                        rb.gravity_scale = f(j, "gravity_scale", rb.gravity_scale);
                        rb.use_gravity = b(j, "use_gravity", true);
                        rb.linear_velocity = vec3(j, "linear_velocity");
                        rb.angular_velocity = vec3(j, "angular_velocity");
                        rb.allow_sleep = b(j, "allow_sleep", true);
                        world.addComponent<ECS::RigidBodyComponent>(entity, rb);
                        ++result.physics_bodies;
                    }
                    if (c.contains("collider") && c["collider"].is_object())
                    {
                        const Json &j = c["collider"];
                        ECS::ColliderComponent col;
                        col.shape = shapeFrom(s(j, "shape", "box"));
                        col.half_extents = vec3(j, "half_extents", col.half_extents);
                        col.radius = f(j, "radius", col.radius);
                        col.height = f(j, "height", col.height);
                        col.center = vec3(j, "center");
                        col.is_trigger = b(j, "is_trigger", false);
                        col.debug_draw = b(j, "debug_draw", true);
                        world.addComponent<ECS::ColliderComponent>(entity, col);
                    }
                    if (c.contains("hinge") && c["hinge"].is_object())
                    {
                        const Json &j = c["hinge"];
                        ECS::HingeJointComponent hinge;
                        if (j.contains("other") && j["other"].is_number())
                            hinge.other = (ECS::EntityId)j["other"].get<int64_t>();
                        hinge.anchor = vec3(j, "anchor", transform.position);
                        hinge.axis = vec3(j, "axis", hinge.axis);
                        hinge.enable_limit = b(j, "enable_limit", false);
                        hinge.min_angle_degrees = f(j, "min_angle", hinge.min_angle_degrees);
                        hinge.max_angle_degrees = f(j, "max_angle", hinge.max_angle_degrees);
                        hinge.enable_motor = b(j, "enable_motor", false);
                        hinge.motor_speed = f(j, "motor_speed", 0.0f);
                        hinge.motor_force = f(j, "motor_force", 0.0f);
                        world.addComponent<ECS::HingeJointComponent>(entity, hinge);
                    }
                    if (c.contains("text") && c["text"].is_object())
                    {
                        const Json &j = c["text"];
                        ECS::TextComponent text;
                        text.text = s(j, "text", "Text");
                        text.size = f(j, "size", text.size);
                        text.color = color(j, "color", text.color);
                        text.offset = vec3(j, "offset");
                        text.outline = f(j, "outline", text.outline);
                        text.outline_color = color(j, "outline_color", text.outline_color);
                        text.billboard = b(j, "billboard", true);
                        text.screen_space = b(j, "screen_space", false);
                        text.depth_test = b(j, "depth_test", true);
                        text.visible = b(j, "visible", true);
                        world.addComponent<ECS::TextComponent>(entity, text);
                    }
                    if (c.contains("tag") && c["tag"].is_object())
                    {
                        ECS::TagComponent tag;
                        tag.tag = s(c["tag"], "tag", "tag");
                        tag.layer = (uint32_t)f(c["tag"], "layer", 0.0f);
                        world.addComponent<ECS::TagComponent>(entity, tag);
                    }
                    if (c.contains("script") && c["script"].is_object())
                    {
                        const Json &j = c["script"];
                        ECS::ScriptComponent sc;
                        const std::string path = s(j, "path");
                        if (!path.empty()) sc.script_path = resolve(root, path);
                        sc.inline_code = s(j, "code");
                        sc.asset_root = root;
                        sc.language = lower(s(j, "language", "lua")) == "js" || lower(s(j, "language")) == "javascript"
                                          ? ECS::ScriptLanguage::JavaScript
                                          : ECS::ScriptLanguage::Lua;
                        if (sc.language == ECS::ScriptLanguage::JavaScript && !engine.hasJS() && !sc.script_path.empty())
                        {
                            std::string lua_path = sc.script_path;
                            const size_t dot = lua_path.find_last_of('.');
                            if (dot != std::string::npos)
                            {
                                lua_path = lua_path.substr(0, dot) + ".lua";
                                if (fileExists(lua_path)) { sc.script_path = lua_path; sc.language = ECS::ScriptLanguage::Lua; }
                            }
                        }
                        sc.enabled = b(j, "enabled", true);
                        world.addComponent<ECS::ScriptComponent>(entity, sc);
                        ++result.scripts;
                    }
                    if (c.contains("audio_listener_2d") && c["audio_listener_2d"].is_object())
                    {
                        const Json &j = c["audio_listener_2d"];
                        ECS::AudioListener2DComponent l2;
                        l2.current = b(j, "current", true);
                        l2.pan_range = f(j, "pan_range", l2.pan_range);
                        world.addComponent<ECS::AudioListener2DComponent>(entity, l2);
                    }
                    if (c.contains("audio_listener_3d") && c["audio_listener_3d"].is_object())
                    {
                        const Json &j = c["audio_listener_3d"];
                        ECS::AudioListener3DComponent l3;
                        l3.current = b(j, "current", true);
                        world.addComponent<ECS::AudioListener3DComponent>(entity, l3);
                    }
                    if (c.contains("audio_player") && c["audio_player"].is_object())
                    {
                        const Json &j = c["audio_player"];
                        ECS::AudioStreamPlayerComponent ap;
                        const std::string sp = s(j, "stream");
                        if (!sp.empty()) ap.stream_path = resolve(root, sp);
                        ap.bus = s(j, "bus", "Master");
                        ap.volume_db = f(j, "volume_db", 0.0f);
                        ap.pitch_scale = f(j, "pitch_scale", 1.0f);
                        ap.pan = f(j, "pan", 0.0f);
                        ap.autoplay = b(j, "autoplay", false);
                        ap.loop = b(j, "loop", false);
                        world.addComponent<ECS::AudioStreamPlayerComponent>(entity, ap);
                    }
                    if (c.contains("audio_player_2d") && c["audio_player_2d"].is_object())
                    {
                        const Json &j = c["audio_player_2d"];
                        ECS::AudioStreamPlayer2DComponent ap2;
                        const std::string sp = s(j, "stream");
                        if (!sp.empty()) ap2.stream_path = resolve(root, sp);
                        ap2.bus = s(j, "bus", "SFX");
                        ap2.volume_db = f(j, "volume_db", 0.0f);
                        ap2.pitch_scale = f(j, "pitch_scale", 1.0f);
                        ap2.max_distance = f(j, "max_distance", ap2.max_distance);
                        ap2.attenuation = f(j, "attenuation", ap2.attenuation);
                        ap2.panning_strength = f(j, "panning_strength", ap2.panning_strength);
                        ap2.autoplay = b(j, "autoplay", false);
                        ap2.loop = b(j, "loop", false);
                        world.addComponent<ECS::AudioStreamPlayer2DComponent>(entity, ap2);
                    }
                    const auto media = selectMedia(c);
                    if (media.sprite != c.end())
                    {
                        const Json &j = *media.sprite;
                        ECS::SpriteAnimationComponent sp;
                        const std::string tex = s(j, "texture", s(j, "atlas", ""));
                        if (!tex.empty())
                            sp.texture = (tex.rfind("builtin:", 0) == 0 || tex.rfind("rt:", 0) == 0)
                                             ? tex : resolve(root, tex);
                        const std::string seq = j.is_string() ? j.get<std::string>() :
                            s(j, "sequence", s(j, "sequence_animation", s(j, "frames", media.sequence_alias ? s(j, "path") : "")));
                        if (!seq.empty()) sp.sequence = resolve(root, seq);
                        sp.columns = std::max(1u, mediaInteger(j, "columns", sp.columns));
                        sp.rows = std::max(1u, mediaInteger(j, "rows", sp.rows));
                        sp.frame_count = std::max(1u, mediaInteger(j, "frame_count", sp.frame_count));
                        sp.fps = f(j, "fps", f(j, "frame_rate", seq.empty() ? sp.fps : -1.f));
                        sp.speed = f(j, "speed", f(j, "playback_speed", sp.speed));
                        const std::string mode_name = s(j, "play_mode", s(j, "playmode", ""));
                        if (!mode_name.empty())
                        {
                            ECS::SpritePlayMode mode;
                            if (ECS::spritePlayModeFromName(mode_name, mode)) sp.play_mode = mode;
                        }
                        else if (j.contains("play_mode") && j["play_mode"].is_number_integer())
                        {
                            sp.play_mode = (ECS::SpritePlayMode)std::clamp(j["play_mode"].get<int>(), 0, 3);
                        }
                        sp.use_sequence_loop = !seq.empty() && !j.contains("loop") &&
                                               !j.contains("play_mode") && !j.contains("playmode");
                        sp.loop = b(j, "loop", sp.loop);
                        if (!mode_name.empty() || (j.contains("play_mode") && j["play_mode"].is_number_integer()))
                            sp.loop = sp.play_mode == ECS::SpritePlayMode::Loop;
                        sp.playing = b(j, "playing", b(j, "autoplay", sp.playing));
                        sp.screen_space = b(j, "screen_space", sp.screen_space);
                        if (const auto width = mediaWidth(j); width != j.end()) sp.size = width->get<float>();
                        sp.rotation_degrees = f(j, "rotation_degrees", f(j, "rotation", sp.rotation_degrees));
                        sp.z_index = mediaInteger(j, "z_index", sp.z_index);
                        sp.screen_position = vec3(j, "screen_position", sp.screen_position);
                        sp.tint = color(j, "tint", sp.tint);
                        sp.billboard = b(j, "billboard", sp.billboard);
                        sp.depth_test = b(j, "depth_test", sp.depth_test);
                        sp.visible = b(j, "visible", sp.visible);
                        sp.flip_h = b(j, "flip_h", sp.flip_h);
                        sp.flip_v = b(j, "flip_v", sp.flip_v);
                        sp.start_frame = mediaInteger<uint32_t>(j, "start_frame");
                        sp.end_frame = mediaInteger<uint32_t>(j, "end_frame");
                        sp.initial_frame = mediaInitialFrame(j);
                        sp.frame = sp.frame_id = sp.last_frame = sp.last_frame_id = sp.initial_frame;
                        world.addComponent<ECS::SpriteAnimationComponent>(entity, sp);
                    }
                    if (media.video != c.end())
                    {
                        const Json &j = *media.video;
                        ECS::VideoComponent v;
                        const std::string path = j.is_string() ? j.get<std::string>() :
                            s(j, "path", s(j, "video", s(j, "video_path", s(j, "source", s(j, "file")))));
                        if (!path.empty())
                            v.path = (path.rfind("builtin:", 0) == 0 || path.rfind("ext://", 0) == 0)
                                         ? path : resolve(root, path);
                        const std::string poster = s(j, "poster", "");
                        if (!poster.empty())
                            v.poster = (poster.rfind("builtin:", 0) == 0 || poster.rfind("rt:", 0) == 0)
                                           ? poster : resolve(root, poster);
                        const bool has_autoplay = j.contains("autoplay");
                        v.autoplay = b(j, "autoplay", b(j, "playing", v.autoplay));
                        v.playing = b(j, "playing", has_autoplay ? v.autoplay : v.playing);
                        const std::string mode = lower(s(j, "play_mode", s(j, "playmode")));
                        v.loop = b(j, "loop", b(j, "looping", mode == "loop"));
                        v.speed = std::max(0.f, f(j, "speed", f(j, "playback_speed", v.speed)));
                        v.audio_enabled = b(j, "audio_enabled", b(j, "play_audio", v.audio_enabled));
                        v.volume = std::clamp(f(j, "volume", v.volume), 0.f, 1.f);
                        v.bus = s(j, "bus", v.bus);
                        v.max_dimension = mediaInteger<uint32_t>(j, "max_dimension");
                        v.initial_frame = mediaInitialFrame(j);
                        v.frame_id = v.last_frame_id = v.initial_frame;
                        v.screen_space = b(j, "screen_space", v.screen_space);
                        if (const auto width = mediaWidth(j); width != j.end()) v.size = width->get<float>();
                        v.rotation_degrees = f(j, "rotation_degrees", f(j, "rotation", v.rotation_degrees));
                        v.z_index = mediaInteger(j, "z_index", v.z_index);
                        v.keep_aspect = b(j, "keep_aspect", v.keep_aspect);
                        v.screen_position = vec3(j, "screen_position", v.screen_position);
                        v.tint = color(j, "tint", v.tint);
                        v.visible = b(j, "visible", v.visible);
                        v.billboard = b(j, "billboard", v.billboard);
                        v.depth_test = b(j, "depth_test", v.depth_test);
                        v.flip_h = b(j, "flip_h", v.flip_h);
                        v.flip_v = b(j, "flip_v", v.flip_v);
                        world.addComponent<ECS::VideoComponent>(entity, v);
                    }
                    if (c.contains("audio_player_3d") && c["audio_player_3d"].is_object())
                    {
                        const Json &j = c["audio_player_3d"];
                        ECS::AudioStreamPlayer3DComponent ap3;
                        const std::string sp = s(j, "stream");
                        if (!sp.empty()) ap3.stream_path = resolve(root, sp);
                        ap3.bus = s(j, "bus", "SFX");
                        ap3.volume_db = f(j, "volume_db", 0.0f);
                        ap3.pitch_scale = f(j, "pitch_scale", 1.0f);
                        Audio::parseAttenuationModel(s(j, "attenuation_model", "inverse"), ap3.attenuation_model);
                        ap3.unit_size = f(j, "unit_size", 4.5f);
                        ap3.max_db = f(j, "max_db", ap3.max_db);
                        ap3.max_distance = f(j, "max_distance", 0.0f);
                        ap3.panning_strength = f(j, "panning_strength", ap3.panning_strength);
                        ap3.attenuation_exponent = f(j, "attenuation_exponent", ap3.attenuation_exponent);
                        ap3.emission_angle_enabled = b(j, "emission_angle_enabled", ap3.emission_angle_enabled);
                        ap3.emission_angle_degrees = f(j, "emission_angle_degrees", ap3.emission_angle_degrees);
                        ap3.emission_angle_filter_attenuation_db =
                            f(j, "emission_angle_filter_attenuation_db", ap3.emission_angle_filter_attenuation_db);
                        ap3.attenuation_filter_cutoff_hz =
                            f(j, "attenuation_filter_cutoff_hz", ap3.attenuation_filter_cutoff_hz);
                        ap3.attenuation_filter_db = f(j, "attenuation_filter_db", ap3.attenuation_filter_db);
                        Audio::parseDopplerTracking(s(j, "doppler_tracking", "idle"), ap3.doppler_tracking);
                        ap3.doppler_scale = f(j, "doppler_scale", ap3.doppler_scale);
                        ap3.occlusion_enabled = b(j, "occlusion_enabled", ap3.occlusion_enabled);
                        ap3.occlusion_damp_db = f(j, "occlusion_damp_db", ap3.occlusion_damp_db);
                        ap3.occlusion_cutoff_hz = f(j, "occlusion_cutoff_hz", ap3.occlusion_cutoff_hz);
                        ap3.occlusion_smoothing = f(j, "occlusion_smoothing", ap3.occlusion_smoothing);
                        ap3.reverb_send_scale = f(j, "reverb_send_scale", ap3.reverb_send_scale);
                        ap3.debug_draw = b(j, "debug_draw", ap3.debug_draw);
                        ap3.autoplay = b(j, "autoplay", false);
                        ap3.loop = b(j, "loop", false);
                        world.addComponent<ECS::AudioStreamPlayer3DComponent>(entity, ap3);
                    }
                    if (c.contains("multiplayer_sync"))
                    {
                        const Json &j = c["multiplayer_sync"];
                        ECS::MultiplayerSyncComponent sync;
                        sync.network_id = j.is_object() && j.contains("network_id") &&
                                          j["network_id"].is_number_integer() && j["network_id"] >= 1 &&
                                          j["network_id"] <= 65535 ? j["network_id"].get<int>() : 0;
                        if (j.is_object() && j.contains("smooth_ms")) sync.smooth_ms = f(j, "smooth_ms", -1.f);
                        world.addComponent<ECS::MultiplayerSyncComponent>(entity, sync);
                    }
                    if (c.contains("audio_reverb_zone") && c["audio_reverb_zone"].is_object())
                    {
                        const Json &j = c["audio_reverb_zone"];
                        ECS::AudioReverbZoneComponent rz;
                        rz.enabled = b(j, "enabled", rz.enabled);
                        Audio::parseReverbZoneShape(s(j, "shape", "box"), rz.shape);
                        rz.radius = f(j, "radius", rz.radius);
                        rz.half_extents = vec3(j, "half_extents", rz.half_extents);
                        rz.blend_distance = f(j, "blend_distance", rz.blend_distance);
                        rz.reverb_bus = s(j, "reverb_bus", rz.reverb_bus);
                        rz.send_level = f(j, "send_level", rz.send_level);
                        rz.override_bus_reverb = b(j, "override_bus_reverb", rz.override_bus_reverb);
                        rz.room_size = f(j, "room_size", rz.room_size);
                        rz.damping = f(j, "damping", rz.damping);
                        rz.wet = f(j, "wet", rz.wet);
                        rz.spread = f(j, "spread", rz.spread);
                        rz.priority = (int32_t)f(j, "priority", (float)rz.priority);
                        rz.debug_draw = b(j, "debug_draw", rz.debug_draw);
                        world.addComponent<ECS::AudioReverbZoneComponent>(entity, rz);
                    }
                    if (c.contains("audio_reactive") && c["audio_reactive"].is_object())
                    {
                        const Json &j = c["audio_reactive"];
                        ECS::AudioReactiveComponent ar;
                        ar.enabled = b(j, "enabled", true);
                        ar.bus = s(j, "bus", "Master");
                        Audio::parseReactiveBand(s(j, "band", "bass"), ar.band);
                        ar.gain = f(j, "gain", 1.0f);
                        ar.smoothing = f(j, "smoothing", 0.25f);
                        ar.drive_particles = b(j, "drive_particles", true);
                        ar.base_emission_rate = f(j, "base_emission_rate", ar.base_emission_rate);
                        ar.reactive_emission_rate = f(j, "reactive_emission_rate", ar.reactive_emission_rate);
                        ar.modulate_color = b(j, "modulate_color", ar.modulate_color);
                        ar.idle_color = color(j, "idle_color", ar.idle_color);
                        ar.peak_color = color(j, "peak_color", ar.peak_color);
                        ar.burst_on_beat = b(j, "burst_on_beat", true);
                        ar.beat_burst_count = (uint32_t)std::max(0.0f, f(j, "beat_burst_count", 36.0f));
                        ar.drive_scale = b(j, "drive_scale", ar.drive_scale);
                        ar.base_scale = vec3(j, "base_scale", ar.base_scale);
                        ar.reactive_scale_add = vec3(j, "reactive_scale_add", ar.reactive_scale_add);
                        world.addComponent<ECS::AudioReactiveComponent>(entity, ar);
                    }
                    const char *pe_key = c.contains("particle_emitter") ? "particle_emitter"
                                         : (c.contains("particles") ? "particles"
                                         : (c.contains("particle") ? "particle" : nullptr));
                    if (pe_key && c[pe_key].is_object())
                    {
                        const Json &j = c[pe_key];
                        ECS::ParticleEmitterComponent emitter;
                        const bool is_full_config = j.contains("version") || j.contains("color_gradient") ||
                                                    j.contains("size_curve") || j.contains("velocity_curve") ||
                                                    j.contains("bursts") || j.contains("sub_emitters");
                        if (is_full_config)
                        {
                            Json cfg = j;
                            if (!cfg.contains("version")) cfg["version"] = 1;
                            Particles::loadEmitterConfig(cfg.dump(), emitter);
                        }
                        else
                        {
                            Particles::applyPreset(emitter, particlePresetFrom(s(j, "preset", "fountain")));
                            emitter.enabled = b(j, "enabled", emitter.enabled);
                            emitter.gpu_simulation = b(j, "gpu_simulation", false);
                            emitter.emitting = b(j, "emitting", emitter.emitting);
                            emitter.capacity = (uint32_t)std::max(1.0f, f(j, "capacity", (float)emitter.capacity));
                            emitter.emission_rate = f(j, "emission_rate", f(j, "rate", emitter.emission_rate));
                            emitter.lifetime_min = f(j, "lifetime_min", emitter.lifetime_min);
                            emitter.lifetime_max = std::max(emitter.lifetime_min, f(j, "lifetime_max", emitter.lifetime_max));
                            emitter.speed_min = f(j, "speed_min", emitter.speed_min);
                            emitter.speed_max = std::max(emitter.speed_min, f(j, "speed_max", emitter.speed_max));
                            emitter.direction = vec3(j, "direction", emitter.direction);
                            emitter.spread = f(j, "spread", emitter.spread);
                            emitter.gravity = vec3(j, "gravity", emitter.gravity);
                            emitter.damping = f(j, "damping", emitter.damping);
                            emitter.turbulence = f(j, "turbulence", emitter.turbulence);
                            emitter.turbulence_frequency = f(j, "turbulence_frequency", emitter.turbulence_frequency);
                            emitter.radial_acceleration = f(j, "radial_acceleration", emitter.radial_acceleration);
                            emitter.vortex_strength = f(j, "vortex_strength", emitter.vortex_strength);
                            emitter.angular_velocity = f(j, "angular_velocity", emitter.angular_velocity);
                            emitter.start_delay = std::max(0.0f, f(j, "start_delay", emitter.start_delay));
                            emitter.duration = std::max(0.0f, f(j, "duration", emitter.duration));
                            emitter.looping = b(j, "looping", emitter.looping);
                            if (j.contains("shape") && j["shape"].is_string())
                                emitter.shape = emissionShapeFrom(j["shape"].get<std::string>(), emitter.shape);
                            if (j.contains("render_mode") && j["render_mode"].is_string())
                                Particles::parseParticleRenderMode(j["render_mode"].get<std::string>(), emitter.render_mode);
                            else if (j.contains("render_mode") && j["render_mode"].is_number_integer())
                            {
                                const auto mode = j["render_mode"].get<uint32_t>();
                                if (mode <= uint32_t(ECS::ParticleRenderMode::Mesh))
                                    emitter.render_mode = ECS::ParticleRenderMode(mode);
                            }
                            emitter.mesh_source = s(j, "mesh_source", "");
                            emitter.soft_distance = std::max(0.f, f(j, "soft_distance", 0.f));
                            emitter.velocity_stretch = f(j, "velocity_stretch", emitter.velocity_stretch);
                            emitter.length_scale = f(j, "length_scale", emitter.length_scale);
                            emitter.sheet_columns = (uint32_t)std::clamp((int)f(j, "sheet_columns", (float)emitter.sheet_columns), 1, 64);
                            emitter.sheet_rows = (uint32_t)std::clamp((int)f(j, "sheet_rows", (float)emitter.sheet_rows), 1, 64);
                            emitter.sheet_fps = std::max(0.0f, f(j, "sheet_fps", emitter.sheet_fps));
                            emitter.sheet_random_start = b(j, "sheet_random_start", emitter.sheet_random_start);
                            emitter.trail_enabled = b(j, "trail_enabled", emitter.trail_enabled);
                            emitter.trail_segments = (uint32_t)std::clamp((int)f(j, "trail_segments", (float)emitter.trail_segments), 2, 32);
                            emitter.trail_lifetime = std::max(0.01f, f(j, "trail_lifetime", emitter.trail_lifetime));
                            emitter.trail_width_scale = std::max(0.01f, f(j, "trail_width_scale", emitter.trail_width_scale));
                            emitter.shape_extents = vec3(j, "shape_extents", vec3(j, "extents", emitter.shape_extents));
                            emitter.shape_radius = f(j, "shape_radius", f(j, "radius", emitter.shape_radius));
                            emitter.shape_angle = f(j, "shape_angle", f(j, "cone_angle", emitter.shape_angle));
                            emitter.local_coords = b(j, "local_coords", emitter.local_coords);
                            emitter.one_shot = b(j, "one_shot", emitter.one_shot);
                            emitter.prewarm = f(j, "prewarm", emitter.prewarm > 0.0f ? emitter.prewarm : 1.2f);
                            emitter.seed = (uint32_t)std::max(1.0f, f(j, "seed", (float)(entity.id + 1)));
                            emitter.base_size = f(j, "base_size", f(j, "size", emitter.base_size));
                            emitter.additive = b(j, "additive", emitter.additive);
                            emitter.blend_mode = emitter.additive ? ECS::BlendMode::Additive : ECS::BlendMode::Alpha;
                            emitter.collision_enabled = b(j, "collision_enabled", b(j, "collision", emitter.collision_enabled));
                            emitter.bounce = f(j, "bounce", emitter.bounce);
                            if (j.contains("start_color") || j.contains("end_color"))
                            {
                                const Math::Color sc_col = color(j, "start_color", Math::Color(1.0f, 0.8f, 0.35f, 0.95f));
                                Math::Color ec_col = color(j, "end_color", Math::Color(sc_col.r, sc_col.g * 0.5f, sc_col.b * 0.25f, 0.0f));
                                if (j.contains("end_color") && j["end_color"].is_array() && j["end_color"].size() == 3)
                                    ec_col.a = 0.0f;
                                Math::Color mid = Math::Color(
                                    (sc_col.r + ec_col.r) * 0.5f,
                                    (sc_col.g + ec_col.g) * 0.5f,
                                    (sc_col.b + ec_col.b) * 0.5f,
                                    sc_col.a * 0.65f);
                                emitter.color_gradient = {{0.0f, sc_col}, {0.55f, mid}, {1.0f, ec_col}};
                            }
                            if (j.contains("start_size") || j.contains("end_size"))
                            {
                                const float s0 = f(j, "start_size", 1.0f);
                                const float s1 = f(j, "end_size", 0.2f);
                                emitter.size_curve = {{0.0f, s0}, {1.0f, s1}};
                            }
                            if (j.contains("texture") && j["texture"].is_string())
                                emitter.texture = j["texture"].get<std::string>();
                            if (j.contains("vfx_asset") && j["vfx_asset"].is_string())
                                emitter.vfx_asset = j["vfx_asset"].get<std::string>();
                        }
                        if (emitter.texture.empty())
                            emitter.texture = "builtin:soft";
                        else if (emitter.texture.rfind("builtin:", 0) != 0 && emitter.texture.rfind("rt:", 0) != 0)
                            emitter.texture = resolve(root, emitter.texture);
                        emitter.initialized = false;
                        emitter.prewarm_remaining = emitter.prewarm;
                        world.addComponent<ECS::ParticleEmitterComponent>(entity, emitter);
                        ++result.particle_emitters;
                    }
                    const char *tr_key = c.contains("trail_renderer") ? "trail_renderer"
                                         : (c.contains("trail") ? "trail" : nullptr);
                    if (tr_key && c[tr_key].is_object())
                    {
                        ECS::TrailRendererComponent trail;
                        Json cfg = c[tr_key];
                        if (cfg.contains("preset") && cfg["preset"].is_string() && !cfg.contains("color_gradient"))
                        {
                            const std::string p = lower(cfg["preset"].get<std::string>());
                            if (p == "fire" || p == "fire_trail") Particles::applyTrailPreset(trail, Particles::TrailPreset::FireTrail);
                            else if (p == "blade" || p == "blade_slash" || p == "slash") Particles::applyTrailPreset(trail, Particles::TrailPreset::BladeSlash);
                            else if (p == "smoke" || p == "smoke_wake") Particles::applyTrailPreset(trail, Particles::TrailPreset::SmokeWake);
                            else Particles::applyTrailPreset(trail, Particles::TrailPreset::EnergyRibbon);
                            trail.enabled = b(cfg, "enabled", trail.enabled);
                            trail.emitting = b(cfg, "emitting", trail.emitting);
                            trail.lifetime = std::max(0.01f, f(cfg, "lifetime", trail.lifetime));
                            trail.width_start = std::max(0.0f, f(cfg, "width_start", trail.width_start));
                            trail.width_end = std::max(0.0f, f(cfg, "width_end", trail.width_end));
                            if (cfg.contains("texture") && cfg["texture"].is_string())
                                trail.texture = cfg["texture"].get<std::string>();
                        }
                        else
                        {
                            if (!cfg.contains("version")) cfg["version"] = 1;
                            Particles::loadTrailConfig(cfg.dump(), trail);
                        }
                        if (trail.texture.empty()) trail.texture = "builtin:soft";
                        else if (trail.texture.rfind("builtin:", 0) != 0 && trail.texture.rfind("rt:", 0) != 0)
                            trail.texture = resolve(root, trail.texture);
                        trail.initialized = false;
                        world.addComponent<ECS::TrailRendererComponent>(entity, std::move(trail));
                    }
                }

                // Shorthand: {"script": "scripts/x.js", "language": "js"}
                if (node.contains("script") && node["script"].is_string())
                {
                    ECS::ScriptComponent sc;
                    sc.script_path = resolve(root, node["script"].get<std::string>());
                    sc.asset_root = root;
                    sc.language = lower(s(node, "language", "lua")) == "js" || lower(s(node, "language")) == "javascript"
                                      ? ECS::ScriptLanguage::JavaScript
                                      : ECS::ScriptLanguage::Lua;
                    world.addComponent<ECS::ScriptComponent>(entity, sc);
                    ++result.scripts;
                }

                by_name[name] = entity;
                ++result.entities;
                return entity;
            }
        } // namespace

        struct PreparedMaterials
        {
            std::vector<Json> definitions;
            std::vector<Render::MaterialProgramPtr> programs;
        };

        // Compile both inline and packaged materials before mutating the scene.
        static bool prepareMaterials(const Json &document, const std::string &root, PreparedMaterials &prepared, std::string &error)
        {
            // ---- materials ----------------------------------------------
            auto &material_defs = prepared.definitions;
            if (document.contains("materials") && document["materials"].is_array())
                for (const Json &j : document["materials"]) material_defs.push_back(j);
            if (document.contains("material_files") && document["material_files"].is_array())
            {
                for (const Json &path_value : document["material_files"])
                {
                    if (!path_value.is_string()) continue;
                    const std::string full = resolve(root, path_value.get<std::string>());
                    std::string text;
                    if (!ResourceIO::readFileText(full, text)) continue;
                    try
                    {
                        Json file = Json::parse(text);
                        if (file.is_array()) for (const Json &j : file) material_defs.push_back(j);
                        else if (file.contains("materials") && file["materials"].is_array())
                            for (const Json &j : file["materials"]) material_defs.push_back(j);
                        else material_defs.push_back(file);
                    }
                    catch (const std::exception &ex)
                    {
                        GEN_LOG_WARN("[Scene] material file %s: %s", full.c_str(), ex.what());
                    }
                }
            }
            prepared.programs.resize(material_defs.size());
            for (size_t i = 0; i < material_defs.size(); ++i)
            {
                const auto &j = material_defs[i];
                if (!j.contains("graph")) continue;
                prepared.programs[i] = Render::loadMaterialGraph(j["graph"], error);
                if (!prepared.programs[i])
                {
                    error = "Material '" + s(j, "name", "material") + "': " + error;
                    return false;
                }
            }
            return true;
        }

        bool validateEntityHierarchy(const Json &document, std::string *error)
        {
            if (!document.is_object())
            {
                if (error) *error = "scene must be an object";
                return false;
            }
            const auto entities = document.find("entities");
            if (entities == document.end()) return true;
            if (!entities->is_array())
            {
                if (error) *error = "entities must be an array";
                return false;
            }
            const size_t count = entities->size();
            // Match loadPreparedDocument: local names take precedence, last name wins.
            // Unresolved parents may belong to the existing world in an additive load.
            std::unordered_map<std::string, size_t> by_name;
            for (size_t i = 0; i < count; ++i)
            {
                const auto &node = (*entities)[i];
                if (!node.is_object())
                {
                    if (error) *error = "entities[" + std::to_string(i) + "] must be an object";
                    return false;
                }
                const bool prefab = node.contains("prefab") ||
                    (node.contains("components") && node["components"].contains("prefab"));
                const auto name = s(node, "name", prefab ? "" : "Entity");
                if (!name.empty()) by_name[name] = i;
            }

            // Each node has at most one parent. Mark each chain iteratively so deep
            // hierarchies cost linear time without using the call stack.
            enum class Mark : uint8_t { New, Visiting, Done };
            std::vector<Mark> marks(count);
            std::vector<size_t> chain;
            for (size_t i = 0; i < count; ++i)
            {
                if (marks[i] != Mark::New) continue;
                chain.clear();
                size_t current = i;
                while (marks[current] != Mark::Done)
                {
                    const auto &node = (*entities)[current];
                    if (marks[current] == Mark::Visiting)
                    {
                        if (error) *error = "cyclic parent hierarchy at entities[" + std::to_string(current) +
                                            "] (" + s(node, "name", "Entity") + ")";
                        return false;
                    }
                    marks[current] = Mark::Visiting;
                    chain.push_back(current);
                    const auto parent = by_name.find(s(node, "parent"));
                    if (parent == by_name.end()) break;
                    current = parent->second;
                }
                for (size_t index : chain) marks[index] = Mark::Done;
            }
            return true;
        }

        bool validateMaterialGraphs(const Json &document, const std::string &asset_root, std::string *error)
        {
            PreparedMaterials prepared;
            std::string message;
            if (prepareMaterials(document, asset_root, prepared, message)) return true;
            if (error) *error = message;
            return false;
        }

        static LoadResult loadPreparedDocument(Engine &engine, const Json &document, const std::string &asset_root,
                                               const std::string &debug_name, const PreparedMaterials &prepared,
                                               std::vector<ECS::Entity> *out_entities, int prefab_depth,
                                               std::vector<std::string> *prefab_stack);

        LoadResult loadFromText(Engine &engine, const std::string &json_text, const std::string &asset_root,
                                const std::string &debug_name, const std::function<void()> &before_apply)
        {
            LoadResult result;
            Json document;
            try
            {
                document = Json::parse(json_text);
            }
            catch (const std::exception &ex)
            {
                result.error = std::string("JSON parse error in ") + debug_name + ": " + ex.what();
                GEN_LOG_ERROR("[Scene] %s", result.error.c_str());
                return result;
            }

            // Fail before changing render settings, creating materials or spawning entities.
            if (!validateComponents(document, debug_name, result.error))
            {
                GEN_LOG_ERROR("[Scene] %s", result.error.c_str());
                return result;
            }

            PreparedMaterials prepared;
            if (!prepareMaterials(document, asset_root, prepared, result.error)) return result;
            Render::RenderSystem &render = engine.render();
            Render::RenderSettings &settings = render.settings();
            ECS::World &world = engine.world();
            const std::string root = asset_root;

            Render::PipelineGraph graph;
            if (document.contains("render") && document["render"].contains("pipeline_graph"))
            {
                try
                {
                    auto embedded = document["render"]["pipeline_graph"];
                    embedded["solo_node"] = 0;
                    if (!graph.loadFromJson(embedded.dump(), &result.error)) return result;
                }
                catch (const std::exception &ex)
                {
                    result.error = ex.what();
                    return result;
                }
                for (auto &node : graph.nodes())
                    if (!node.asset.empty())
                    {
                        node.asset = resolve(root, node.asset);
                        if (node.kind == Render::GraphNodeKind::GaussianSplats && !root.empty())
                            node.asset = std::filesystem::absolute(node.asset).lexically_normal().string();
                    }
            }
            if (before_apply) before_apply();
            const bool fresh_world = world.entityCount() == 0;
            render.pipelineGraph() = std::move(graph);
            render.resetSurfaceFx();
            render.resetTaaHistory();
            render.resetResolution();
            settings.pipeline_mode = Render::PipelineMode::Forward;
            settings.use_pipeline_graph = false;
            settings.framegraph = Render::RenderSettings{}.framegraph;
            {
                const Render::RenderSettings defaults{};
                settings.shadow_map_size = defaults.shadow_map_size;
                settings.shadow_cascades = defaults.shadow_cascades;
                settings.shadow_max_distance = defaults.shadow_max_distance;
                settings.shadow_cascade_lambda = defaults.shadow_cascade_lambda;
                settings.shadow_debug_cascades = defaults.shadow_debug_cascades;
                settings.forward_plus_enabled = defaults.forward_plus_enabled;
                settings.forward_plus_tile_size = defaults.forward_plus_tile_size;
                settings.forward_plus_debug_heatmap = defaults.forward_plus_debug_heatmap;
                settings.vt_budget = defaults.vt_budget;
                settings.vt_borders = defaults.vt_borders;
                settings.ddgi = defaults.ddgi;
                settings.volume_fog = defaults.volume_fog;
                settings.volume_clouds = defaults.volume_clouds;
                settings.ddgi_strength = defaults.ddgi_strength;
                settings.probe_spacing = defaults.probe_spacing;
                settings.probe_center = defaults.probe_center;
                settings.probe_budget = defaults.probe_budget;
                settings.volume_steps = defaults.volume_steps;
                settings.fog_density = defaults.fog_density;
                settings.fog_height = defaults.fog_height;
                settings.cloud_cover = defaults.cloud_cover;
                settings.cloud_base = defaults.cloud_base;
                settings.cloud_speed = defaults.cloud_speed;
                settings.taa_enabled = defaults.taa_enabled;
                settings.taa_blend = defaults.taa_blend;
                settings.taa_variance_gamma = defaults.taa_variance_gamma;
                settings.taa_sharpen = defaults.taa_sharpen;
                settings.vrs_enabled = defaults.vrs_enabled;
                settings.fuse_output = defaults.fuse_output;
                settings.prewarm_pipelines = defaults.prewarm_pipelines;
                settings.effect_tier = defaults.effect_tier;
                const auto render_json = document.find("render");
                const bool authored = render_json != document.end() &&
                    (render_json->contains("render_scale") || render_json->contains("dynamic_resolution"));
                settings.setResolutionDefaults(engine.config().resolution_preset, authored);
                settings.async_compute = defaults.async_compute;
                settings.gpu_driven_enabled = defaults.gpu_driven_enabled;
                settings.gpu_cull_enabled = defaults.gpu_cull_enabled;
                settings.gpu_cull_freeze_camera = defaults.gpu_cull_freeze_camera;
                settings.gpu_cull_max_distance = defaults.gpu_cull_max_distance;
                settings.gpu_driven_min_batch = defaults.gpu_driven_min_batch;
                render.resetFrozenCullFrustum();
                settings.mesh_shader_enabled = defaults.mesh_shader_enabled;
                settings.meshlet_frustum_cull = defaults.meshlet_frustum_cull;
                settings.meshlet_cone_cull = defaults.meshlet_cone_cull;
                settings.meshlet_freeze_cull = defaults.meshlet_freeze_cull;
                settings.meshlet_debug_mode = defaults.meshlet_debug_mode;
                render.resetFrozenMeshletCull();
                settings.transparent_overdraw_view = defaults.transparent_overdraw_view;
                settings.transparent_batch_coalescing = defaults.transparent_batch_coalescing;
                settings.transparent_tight_billboards = defaults.transparent_tight_billboards;
                settings.transparent_alpha_discard = defaults.transparent_alpha_discard;
                settings.transparent_particle_resolution = defaults.transparent_particle_resolution;
                settings.transparent_auto_half_res_fill = defaults.transparent_auto_half_res_fill;
                settings.transparent_transmittance_cull = defaults.transparent_transmittance_cull;
                settings.transparent_max_particle_screen_size = defaults.transparent_max_particle_screen_size;
                settings.transparent_overdraw_budget = defaults.transparent_overdraw_budget;
            }
            // ---- render settings ----------------------------------------
            if (document.contains("render") && document["render"].is_object())
            {
                const Json &j = document["render"];
                const std::string tonemap = lower(s(j, "tonemap"));
                if (tonemap == "none") settings.tonemap_mode = Render::TonemapMode::None;
                if (tonemap == "reinhard") settings.tonemap_mode = Render::TonemapMode::Reinhard;
                if (tonemap == "aces") settings.tonemap_mode = Render::TonemapMode::Aces;
                const std::string shading = lower(s(j, "shading"));
                if (shading == "blinn_phong" || shading == "blinn") settings.shading_mode = Render::ShadingMode::BlinnPhong;
                if (shading == "unlit") settings.shading_mode = Render::ShadingMode::Unlit;
                if (shading == "cook_torrance" || shading == "pbr") settings.shading_mode = Render::ShadingMode::CookTorrance;
                settings.exposure = f(j, "exposure", settings.exposure);
                settings.gamma = f(j, "gamma", settings.gamma);
                settings.saturation = f(j, "saturation", settings.saturation);
                settings.vignette = f(j, "vignette", settings.vignette);
                settings.ambient_color = color(j, "ambient", settings.ambient_color);
                settings.ambient_intensity = f(j, "ambient_intensity", settings.ambient_intensity);
                settings.sky_tint = color(j, "sky_tint", settings.sky_tint);
                settings.ground_tint = color(j, "ground_tint", settings.ground_tint);
                settings.env_intensity = f(j, "env_intensity", settings.env_intensity);
                settings.env_rotation_degrees = f(j, "env_rotation", settings.env_rotation_degrees);
                settings.use_ibl = b(j, "ibl", settings.use_ibl);
                settings.show_skybox = b(j, "skybox", settings.show_skybox);
                settings.frustum_culling = b(j, "frustum_culling", settings.frustum_culling);
                settings.draw_text_components = b(j, "text_components", settings.draw_text_components);
                settings.framegraph = b(j, "framegraph", settings.framegraph);
                settings.shadows_enabled = b(j, "shadows", settings.shadows_enabled);
                settings.fg_shadows = b(j, "fg_shadows", settings.shadows_enabled || settings.fg_shadows);
                settings.shadow_strength = f(j, "shadow_strength", settings.shadow_strength);
                settings.shadow_map_size = (uint32_t)std::clamp(mediaInteger<int>(j, "shadow_map_size", (int)settings.shadow_map_size), 256, 4096);
                settings.shadow_cascades = (uint32_t)std::clamp(mediaInteger<int>(j, "shadow_cascades", (int)settings.shadow_cascades), 1, 4);
                settings.shadow_max_distance = std::max(5.0f, f(j, "shadow_max_distance", settings.shadow_max_distance));
                settings.shadow_cascade_lambda = std::clamp(f(j, "shadow_cascade_lambda", settings.shadow_cascade_lambda), 0.0f, 1.0f);
                settings.shadow_debug_cascades = b(j, "shadow_debug_cascades", settings.shadow_debug_cascades);
                settings.forward_plus_enabled = b(j, "forward_plus", settings.forward_plus_enabled);
                settings.forward_plus_tile_size = (uint32_t)std::clamp(mediaInteger<int>(j, "forward_plus_tile_size", (int)settings.forward_plus_tile_size), 8, 64);
                settings.forward_plus_debug_heatmap = b(j, "forward_plus_heatmap", settings.forward_plus_debug_heatmap);
                settings.vt_budget = uint32_t(std::clamp(mediaInteger<int>(j, "vt_budget", int(settings.vt_budget)), 0, 8));
                settings.vt_borders = b(j, "vt_borders", settings.vt_borders);
                settings.ddgi = b(j, "ddgi", settings.ddgi);
                settings.volume_fog = b(j, "volume_fog", settings.volume_fog);
                settings.volume_clouds = b(j, "volume_clouds", settings.volume_clouds);
                settings.ddgi_strength = std::clamp(f(j, "ddgi_strength", settings.ddgi_strength), 0.0f, 5.0f);
                settings.probe_spacing = std::clamp(f(j, "probe_spacing", settings.probe_spacing), 0.5f, 12.0f);
                settings.probe_center = vec3(j, "probe_center", settings.probe_center);
                settings.probe_budget = (uint32_t)std::clamp(mediaInteger<int>(j, "probe_budget", (int)settings.probe_budget), 1, 36);
                settings.volume_steps = (uint32_t)std::clamp(mediaInteger<int>(j, "volume_steps", (int)settings.volume_steps), 6, 40);
                settings.fog_density = std::clamp(f(j, "fog_density", settings.fog_density), 0.0f, 0.25f);
                settings.fog_height = std::clamp(f(j, "fog_height", settings.fog_height), -100.0f, 100.0f);
                settings.cloud_cover = std::clamp(f(j, "cloud_cover", settings.cloud_cover), 0.0f, 1.0f);
                settings.cloud_base = std::clamp(f(j, "cloud_base", settings.cloud_base), -100.0f, 500.0f);
                settings.cloud_speed = std::clamp(f(j, "cloud_speed", settings.cloud_speed), -1.0f, 1.0f);
                settings.taa_enabled = b(j, "taa", settings.taa_enabled);
                settings.taa_blend = std::clamp(f(j, "taa_blend", settings.taa_blend), 0.0f, 0.96f);
                settings.taa_variance_gamma = std::clamp(f(j, "taa_variance_gamma", settings.taa_variance_gamma), 0.5f, 3.0f);
                settings.taa_sharpen = std::clamp(f(j, "taa_sharpen", settings.taa_sharpen), 0.0f, 0.5f);
                settings.vrs_enabled = b(j, "vrs", settings.vrs_enabled);
                settings.fuse_output = b(j, "fuse_output", settings.fuse_output);
                settings.prewarm_pipelines = b(j, "prewarm_pipelines", false);
                settings.effect_tier = Render::parseTier(lower(s(j, "quality_tier")));
                settings.dynamic_resolution = b(j, "dynamic_resolution", settings.dynamic_resolution);
                settings.render_scale = std::clamp(f(j, "render_scale", settings.render_scale), 0.5f, 1.f);
                // An explicit desktop default can differ from the mobile Quality preset.
                settings.resolution_floor_authored = j.contains("min_render_scale");
                settings.resolution_budget_authored = j.contains("target_gpu_ms");
                settings.min_render_scale = std::clamp(f(j, "min_render_scale", settings.min_render_scale), 0.5f, 1.f);
                settings.target_gpu_ms = std::clamp(f(j, "target_gpu_ms", settings.target_gpu_ms), 0.25f, 100.f);
                settings.async_compute = b(j, "async_compute", settings.async_compute);
                settings.gpu_driven_enabled = b(j, "gpu_driven", settings.gpu_driven_enabled);
                settings.gpu_cull_enabled = b(j, "gpu_cull", settings.gpu_cull_enabled);
                settings.gpu_cull_freeze_camera = b(j, "gpu_cull_freeze_camera", settings.gpu_cull_freeze_camera);
                settings.gpu_cull_max_distance = std::max(0.0f, f(j, "gpu_cull_max_distance", settings.gpu_cull_max_distance));
                settings.gpu_driven_min_batch = (uint32_t)std::clamp(
                    mediaInteger<int>(j, "gpu_driven_min_batch", (int)settings.gpu_driven_min_batch), 1, 64);
                settings.mesh_shader_enabled = b(j, "mesh_shader", settings.mesh_shader_enabled);
                settings.meshlet_frustum_cull = b(j, "meshlet_frustum_cull", settings.meshlet_frustum_cull);
                settings.meshlet_cone_cull = b(j, "meshlet_cone_cull", settings.meshlet_cone_cull);
                settings.meshlet_freeze_cull = b(j, "meshlet_freeze_cull", settings.meshlet_freeze_cull);
                settings.meshlet_debug_mode = (uint32_t)std::clamp(
                    mediaInteger<int>(j, "meshlet_debug_mode", (int)settings.meshlet_debug_mode), 0, 2);
                settings.transparent_overdraw_view = b(j, "transparent_overdraw_view", settings.transparent_overdraw_view);
                settings.transparent_batch_coalescing = b(j, "transparent_batch_coalescing", settings.transparent_batch_coalescing);
                settings.transparent_tight_billboards = b(j, "transparent_tight_billboards", settings.transparent_tight_billboards);
                settings.transparent_alpha_discard = b(j, "transparent_alpha_discard", settings.transparent_alpha_discard);
                if (j.contains("transparent_particle_resolution"))
                    settings.transparent_particle_resolution = Render::parseTransparentResolution(lower(s(j, "transparent_particle_resolution")));
                settings.transparent_auto_half_res_fill = std::clamp(
                    f(j, "transparent_auto_half_res_fill", settings.transparent_auto_half_res_fill), 0.25f, 32.0f);
                settings.transparent_transmittance_cull = b(j, "transparent_transmittance_cull", settings.transparent_transmittance_cull);
                settings.transparent_max_particle_screen_size = std::clamp(
                    f(j, "transparent_max_particle_screen_size", settings.transparent_max_particle_screen_size), 0.0f, 1.0f);
                settings.transparent_overdraw_budget = (uint32_t)std::clamp(
                    mediaInteger<int>(j, "transparent_overdraw_budget", (int)settings.transparent_overdraw_budget), 0, 64);
                settings.fg_ssao = b(j, "ssao", settings.fg_ssao);
                settings.ssao_intensity = f(j, "ssao_intensity", settings.ssao_intensity);
                settings.ssao_radius = f(j, "ssao_radius", settings.ssao_radius);
                settings.fg_bloom = b(j, "bloom", settings.fg_bloom);
                settings.bloom_intensity = f(j, "bloom_intensity", settings.bloom_intensity);
                settings.bloom_threshold = f(j, "bloom_threshold", settings.bloom_threshold);
                const std::string pipeline = lower(s(j, "pipeline", "forward"));
                settings.use_pipeline_graph = pipeline == "graph";
                if (!j.contains("pipeline_graph") && settings.use_pipeline_graph)
                    render.pipelineGraph().loadPreset(Render::PipelinePreset::CinematicPbr);
                settings.pipeline_mode = pipeline == "custom" ? Render::PipelineMode::Custom : Render::PipelineMode::Forward;
                if (j.contains("post_effect") && j["post_effect"].is_string())
                {
                    Render::PostEffect effect;
                    if (Render::postEffectFromName(j["post_effect"].get<std::string>(), effect)) settings.post_effect = effect;
                }
                if (j.contains("post_params") && numericArray(j["post_params"], 4) && j["post_params"].size() >= 2)
                {
                    const Json &pp = j["post_params"];
                    settings.post_params = Math::Vec4(
                        pp[0].get<float>(), pp[1].get<float>(),
                        pp.size() > 2 ? pp[2].get<float>() : 0.0f,
                        pp.size() > 3 ? pp[3].get<float>() : 0.0f);
                }
                settings.post_tint = color(j, "post_tint", settings.post_tint);
            }

            // ---- environment --------------------------------------------
            if (document.contains("environment") && document["environment"].is_object())
            {
                const Json &j = document["environment"];
                ECS::Entity env_entity = world.createEntity("Environment");
                world.addComponent<ECS::TransformComponent>(env_entity);
                ECS::EnvironmentComponent env;
                const std::string hdr = s(j, "hdr");
                if (!hdr.empty())
                {
                    const std::string full = resolve(root, hdr);
                    env.hdr_equirect_path = fileExists(full) ? full : "";
                }
                env.env_intensity = f(j, "intensity", 1.0f);
                env.env_rotation_degrees = f(j, "rotation", 0.0f);
                env.show_skybox = b(j, "skybox", true);
                env.use_ibl = b(j, "ibl", true);
                env.ibl_dirty = true;
                world.addComponent<ECS::EnvironmentComponent>(env_entity, env);
                ++result.entities;
            }

            if (fresh_world && engine.hasPhysics())
                engine.physics().settings().backend = Physics::Backend::Builtin;
            // ---- physics settings ---------------------------------------
            if (document.contains("physics") && document["physics"].is_object())
            {
                const Json &j = document["physics"];
                Physics::PhysicsSettings &ps = engine.physics().settings();
                if (j.contains("backend"))
                    ps.backend = j.at("backend") == "jolt" ? Physics::Backend::Jolt : Physics::Backend::Builtin;
                ps.gravity = vec3(j, "gravity", ps.gravity);
                ps.fixed_timestep = f(j, "fixed_timestep", ps.fixed_timestep);
                ps.solver_iterations = (uint32_t)std::max(1.0f, f(j, "iterations", (float)ps.solver_iterations));
                ps.enabled = b(j, "enabled", true);
                ps.debug_draw = b(j, "debug_draw", false);
                ps.sleeping = b(j, "sleeping", true);
            }

            // ---- audio bus layout & mix snapshot ------------------------
            if (document.contains("audio") && document["audio"].is_object() && engine.hasAudio())
            {
                const Json &aj = document["audio"];
                const std::string layout_ref = s(aj, "bus_layout");
                if (!layout_ref.empty())
                {
                    const std::string full = resolve(root, layout_ref);
                    std::string aerr;
                    if (!engine.audio().loadBusLayoutFile(full, &aerr))
                        GEN_LOG_WARN("[Scene] audio.bus_layout '%s': %s", full.c_str(), aerr.c_str());
                }
                const std::string snap = s(aj, "active_snapshot");
                if (!snap.empty() && engine.audio().hasSnapshot(snap))
                    engine.audio().applySnapshot(snap, 0.0f);
            }

            LoadResult ent_res = loadPreparedDocument(engine, document, root, debug_name, prepared, nullptr, 0, nullptr);
            if (!ent_res.ok)
            {
                result.error = ent_res.error;
                return result;
            }
            render.onSceneLoaded(world, engine.config().headless);
            result.entities += ent_res.entities;
            result.materials += ent_res.materials;
            result.scripts += ent_res.scripts;
            result.physics_bodies += ent_res.physics_bodies;
            result.particle_emitters += ent_res.particle_emitters;
            result.ok = true;
            GEN_LOG_INFO("[Scene] '%s': %zu entities, %zu materials, %zu scripts, %zu physics bodies",
                         debug_name.c_str(), result.entities, result.materials, result.scripts, result.physics_bodies);
            return result;
        }

        LoadResult loadEntitiesFromDocument(Engine &engine, const Json &document, const std::string &asset_root,
                                            const std::string &debug_name, std::vector<ECS::Entity> *out_entities,
                                            int prefab_depth, std::vector<std::string> *prefab_stack)
        {
            LoadResult result;
            if (!validateComponents(document, debug_name, result.error))
            {
                GEN_LOG_ERROR("[Scene] %s", result.error.c_str());
                return result;
            }

            PreparedMaterials prepared;
            if (!prepareMaterials(document, asset_root, prepared, result.error)) return result;
            return loadPreparedDocument(engine, document, asset_root, debug_name, prepared, out_entities, prefab_depth, prefab_stack);
        }

        static LoadResult loadPreparedDocument(Engine &engine, const Json &document, const std::string &asset_root,
                                               const std::string &debug_name, const PreparedMaterials &prepared,
                                               std::vector<ECS::Entity> *out_entities, int prefab_depth,
                                               std::vector<std::string> *prefab_stack)
        {
            LoadResult result;
            Render::RenderSystem &render = engine.render();
            ECS::World &world = engine.world();
            const std::string root = asset_root;

            for (size_t i = 0; i < prepared.definitions.size(); ++i)
            {
                const auto &j = prepared.definitions[i];
                if (!j.is_object()) continue;
                Render::MaterialPtr material = render.scene().createMaterial(s(j, "name", "material"));
                if (prepared.programs[i]) material->setGraph(prepared.programs[i]);
                material->base_color = color(j, "base_color", Math::Color(1, 1, 1, 1));
                material->metallic = f(j, "metallic", 0.0f);
                material->roughness = f(j, "roughness", 0.5f);
                material->clearcoat = f(j, "clearcoat", 0.0f);
                material->clearcoat_roughness = f(j, "clearcoat_roughness", 0.0f);
                material->transmission = f(j, "transmission", 0.0f);
                material->fx = readSurfaceFx(j);
                material->ior = f(j, "ior", 1.5f);
                material->anisotropy = f(j, "anisotropy", 0.0f);
                material->anisotropy_rotation = f(j, "anisotropy_rotation", 0.0f);
                material->transmission_thickness = f(j, "transmission_thickness", 0.0f);
                material->emissive = color(j, "emissive", Math::Color(0, 0, 0, 1));
                material->emissive_strength = f(j, "emissive_strength", 1.0f);
                material->normal_scale = f(j, "normal_scale", 1.0f);
                material->occlusion_strength = f(j, "occlusion_strength", 1.0f);
                material->alpha_cutoff = f(j, "alpha_cutoff", 0.5f);
                material->subsurface = f(j, "subsurface", 0.0f);
                material->subsurface_color = color(j, "subsurface_color", Math::Color(1.0f, 0.45f, 0.32f, 1.0f));
                material->coat_normal_scale = f(j, "coat_normal_scale", 1.0f);
                material->attenuation_distance = f(j, "attenuation_distance", 0.0f);
                material->attenuation_color = color(j, "attenuation_color", Math::Color(1, 1, 1, 1));
                material->extension_uv1 = j.value("extension_uv1", 0u) & 255u;
                material->sheen = f(j, "sheen", 0.0f);
                material->sheen_roughness = f(j, "sheen_roughness", 0.6f);
                material->sheen_color = color(j, "sheen_color", Math::Color(0.9f, 0.88f, 0.85f, 1.0f));
                material->thickness = f(j, "thickness", 1.0f);
                material->uv_scale = vec2(j, "uv_scale", Math::Vec2(1.0f, 1.0f));
                material->uv_offset = vec2(j, "uv_offset", Math::Vec2(0.0f, 0.0f));
                material->shading = shadingFrom(s(j, "shading", "default"));
                material->blend = blendFrom(s(j, "blend", "opaque"));
                material->cull = cullFrom(s(j, "cull", "back"));
                material->double_sided = b(j, "double_sided", false);
                material->depth_test = b(j, "depth_test", true);
                material->depth_write = b(j, "depth_write", true);
                if (j.contains("textures") && j["textures"].is_object())
                {
                    for (auto it = j["textures"].begin(); it != j["textures"].end(); ++it)
                    {
                        Render::TextureSlot slot;
                        if (!Render::textureSlotFromName(it.key(), slot) || !it.value().is_string()) continue;
                        const std::string full = resolve(root, it.value().get<std::string>());
                        if (!material->setTexture(slot, full))
                            GEN_LOG_WARN("[Scene] texture '%s' missing for material '%s'", full.c_str(),
                                         material->name.c_str());
                    }
                }
                material->touch();
                ++result.materials;
            }

            // ---- entities -----------------------------------------------
            std::unordered_map<std::string, ECS::Entity> by_name;
            std::unordered_map<std::string, Reflect::MeshAssetPtr> mesh_cache;
            std::vector<std::pair<std::string, ECS::Entity>> parent_links;
            if (document.contains("entities") && document["entities"].is_array())
            {
                for (const Json &j : document["entities"])
                {
                    if (!j.is_object()) continue;
                    const Json *prefab_spec = nullptr;
                    if (j.contains("prefab") && j["prefab"].is_object())
                        prefab_spec = &j["prefab"];
                    else if (j.contains("components") && j["components"].is_object() &&
                             j["components"].contains("prefab") && j["components"]["prefab"].is_object())
                        prefab_spec = &j["components"]["prefab"];

                    if (prefab_spec)
                    {
                        const std::string src = s(*prefab_spec, "source");
                        Json overrides = prefab_spec->contains("overrides") && (*prefab_spec)["overrides"].is_object()
                                             ? (*prefab_spec)["overrides"]
                                             : Json::object();
                        // Inline transform/mesh/component fields on the instance node merge onto root ("").
                        Json root_inline = Json::object();
                        if (j.contains("transform") && j["transform"].is_object()) root_inline["transform"] = j["transform"];
                        if (j.contains("mesh") && j["mesh"].is_object()) root_inline["mesh"] = j["mesh"];
                        if (j.contains("material") && j["material"].is_string()) root_inline["material"] = j["material"];
                        if (j.contains("components") && j["components"].is_object())
                        {
                            Json extra_comps = j["components"];
                            extra_comps.erase("prefab");
                            if (!extra_comps.empty()) root_inline["components"] = std::move(extra_comps);
                        }
                        if (!root_inline.empty())
                        {
                            if (!overrides.contains("") || !overrides[""].is_object()) overrides[""] = Json::object();
                            mergeJsonPatch(overrides[""], root_inline);
                        }

                        const std::string ename = s(j, "name");
                        const PrefabResult pr = instantiatePrefabFromFile(
                            engine, src, root, ECS::nullEntity(), ename, overrides, prefab_depth + 1, prefab_stack);
                        if (!pr.ok || !pr.root.valid())
                        {
                            result.error = pr.error.empty() ? ("failed to instantiate prefab: " + src) : pr.error;
                            GEN_LOG_ERROR("[Scene] %s", result.error.c_str());
                            return result;
                        }
                        if (!ename.empty()) by_name[ename] = pr.root;
                        else by_name[world.entityName(pr.root)] = pr.root;
                        const std::string parent = s(j, "parent");
                        if (!parent.empty()) parent_links.push_back({parent, pr.root});
                        result.entities += pr.entities.size();
                        if (out_entities) out_entities->push_back(pr.root);
                        continue;
                    }

                    ECS::Entity entity = buildEntity(engine, j, root, by_name, mesh_cache, result);
                    const std::string parent = s(j, "parent");
                    if (!parent.empty()) parent_links.push_back({parent, entity});
                    if (j.contains("hinge_other") && j["hinge_other"].is_number())
                    {
                        if (ECS::HingeJointComponent *hinge = world.getComponent<ECS::HingeJointComponent>(entity))
                            hinge->other = (ECS::EntityId)j["hinge_other"].get<int64_t>();
                    }
                    if (out_entities) out_entities->push_back(entity);
                }
            }
            for (const auto &link : parent_links)
            {
                const auto it = by_name.find(link.first);
                const auto parent = it != by_name.end() ? it->second : world.findEntity(link.first);
                // An unnamed prefab may only acquire its actual name during instantiation.
                if (parent.valid() && !world.setParent(link.second, parent))
                {
                    result.error = debug_name + ": invalid parent '" + link.first + "' for '" +
                                   world.entityName(link.second) + "'";
                    return result;
                }
            }
            result.ok = true;
            return result;
        }

        LoadResult loadFromFile(Engine &engine, const std::string &scene_path, const std::string &asset_root,
                                const std::function<void()> &before_apply)
        {
            LoadResult result;
            std::string text;
            if (!ResourceIO::readFileText(scene_path, text))
            {
                result.error = "cannot read scene: " + scene_path;
                GEN_LOG_ERROR("[Scene] %s", result.error.c_str());
                return result;
            }
            return loadFromText(engine, text, asset_root, ResourceIO::pathFilename(scene_path), before_apply);
        }

        namespace
        {
            Json toJsonVec2(const Math::Vec2 &v) { return Json::array({v.x, v.y}); }
            Json toJsonVec3(const Math::Vec3 &v) { return Json::array({v.x, v.y, v.z}); }
            Json toJsonQuat(const Math::Quat &q) { return Json::array({q.x, q.y, q.z, q.w}); }
            Json toJsonColor(const Math::Color &c) { return Json::array({c.r, c.g, c.b, c.a}); }

            std::string makeRelative(const std::string &path, const std::string &root)
            {
                if (path.empty() || root.empty()) return path;
                std::string norm_root = root;
                if (!norm_root.empty() && norm_root.back() != '/' && norm_root.back() != '\\')
                    norm_root.push_back('/');
                if (path.rfind(norm_root, 0) == 0)
                    return path.substr(norm_root.size());
                std::error_code ec;
                const std::filesystem::path p = std::filesystem::weakly_canonical(std::filesystem::u8path(path), ec);
                const std::filesystem::path r = std::filesystem::weakly_canonical(std::filesystem::u8path(root), ec);
                if (!ec)
                {
                    const std::filesystem::path rel = p.lexically_relative(r);
                    const std::string rel_str = rel.generic_string();
                    if (!rel_str.empty() && rel_str.rfind("..", 0) != 0)
                        return rel_str;
                }
                return path;
            }

            const char *shadingToName(Render::MaterialShading s)
            {
                switch (s)
                {
                case Render::MaterialShading::CookTorrance: return "cook_torrance";
                case Render::MaterialShading::BlinnPhong: return "blinn_phong";
                case Render::MaterialShading::Unlit: return "unlit";
                case Render::MaterialShading::Subsurface: return "subsurface";
                case Render::MaterialShading::Cloth: return "cloth";
                case Render::MaterialShading::SurfaceFx: return "surface_fx";
                default: return "default";
                }
            }

            const char *blendToName(Render::MaterialBlend b)
            {
                switch (b)
                {
                case Render::MaterialBlend::Masked: return "masked";
                case Render::MaterialBlend::Transparent: return "transparent";
                case Render::MaterialBlend::Additive: return "additive";
                default: return "opaque";
                }
            }

            const char *cullToName(Render::MaterialCull c)
            {
                switch (c)
                {
                case Render::MaterialCull::Front: return "front";
                case Render::MaterialCull::None: return "none";
                default: return "back";
                }
            }

            const char *bodyTypeToName(ECS::BodyType t)
            {
                switch (t)
                {
                case ECS::BodyType::Static: return "static";
                case ECS::BodyType::Kinematic: return "kinematic";
                default: return "dynamic";
                }
            }

            const char *shapeToName(ECS::ColliderShape s)
            {
                switch (s)
                {
                case ECS::ColliderShape::Sphere: return "sphere";
                case ECS::ColliderShape::Plane: return "plane";
                case ECS::ColliderShape::Capsule: return "capsule";
                default: return "box";
                }
            }
        } // namespace

        static Json serializeScene(Engine &engine, const std::string &asset_root, const std::string &scene_name)
        {
            Json doc;
            doc["name"] = scene_name;
            doc["version"] = 2;

            const Render::RenderSystem &render = engine.render();
            const Render::RenderSettings &rs = render.settings();
            Json rj;
            rj["tonemap"] = rs.tonemap_mode == Render::TonemapMode::None ? "none"
                            : rs.tonemap_mode == Render::TonemapMode::Reinhard ? "reinhard" : "aces";
            rj["shading"] = rs.shading_mode == Render::ShadingMode::BlinnPhong ? "blinn_phong"
                            : rs.shading_mode == Render::ShadingMode::Unlit ? "unlit" : "cook_torrance";
            rj["exposure"] = rs.exposure;
            rj["gamma"] = rs.gamma;
            rj["saturation"] = rs.saturation;
            rj["vignette"] = rs.vignette;
            rj["ambient"] = toJsonColor(rs.ambient_color);
            rj["ambient_intensity"] = rs.ambient_intensity;
            rj["sky_tint"] = toJsonColor(rs.sky_tint);
            rj["ground_tint"] = toJsonColor(rs.ground_tint);
            rj["env_intensity"] = rs.env_intensity;
            rj["env_rotation"] = rs.env_rotation_degrees;
            rj["ibl"] = rs.use_ibl;
            rj["skybox"] = rs.show_skybox;
            rj["frustum_culling"] = rs.frustum_culling;
            rj["text_components"] = rs.draw_text_components;
            rj["framegraph"] = rs.framegraph;
            rj["fg_shadows"] = rs.fg_shadows;
            if (!rs.fuse_output) rj["fuse_output"] = false;
            if (rs.prewarm_pipelines) rj["prewarm_pipelines"] = true;
            rj["pipeline"] = rs.pipeline_mode == Render::PipelineMode::Custom ? "custom" :
                             rs.use_pipeline_graph ? "graph" : "forward";
            if (rs.use_pipeline_graph)
            {
                rj["pipeline_graph"] = Json::parse(render.pipelineGraph().saveToJson());
                rj["pipeline_graph"]["solo_node"] = 0;
                for (auto &node : rj["pipeline_graph"]["nodes"])
                    if (node.contains("asset")) node["asset"] = makeRelative(node["asset"].get<std::string>(), asset_root);
            }
            rj["shadows"] = rs.shadows_enabled;
            rj["shadow_strength"] = rs.shadow_strength;
            rj["shadow_map_size"] = rs.shadow_map_size;
            rj["shadow_cascades"] = rs.shadow_cascades;
            rj["shadow_max_distance"] = rs.shadow_max_distance;
            rj["shadow_cascade_lambda"] = rs.shadow_cascade_lambda;
            rj["shadow_debug_cascades"] = rs.shadow_debug_cascades;
            rj["forward_plus"] = rs.forward_plus_enabled;
            rj["forward_plus_tile_size"] = rs.forward_plus_tile_size;
            rj["forward_plus_heatmap"] = rs.forward_plus_debug_heatmap;
            rj["ddgi"] = rs.ddgi;
            rj["volume_fog"] = rs.volume_fog;
            rj["volume_clouds"] = rs.volume_clouds;
            rj["ddgi_strength"] = rs.ddgi_strength;
            rj["probe_spacing"] = rs.probe_spacing;
            rj["probe_center"] = toJsonVec3(rs.probe_center);
            rj["vt_budget"] = rs.vt_budget;
            rj["vt_borders"] = rs.vt_borders;
            rj["probe_budget"] = rs.probe_budget;
            rj["volume_steps"] = rs.volume_steps;
            rj["fog_density"] = rs.fog_density;
            rj["fog_height"] = rs.fog_height;
            rj["cloud_cover"] = rs.cloud_cover;
            rj["cloud_base"] = rs.cloud_base;
            rj["cloud_speed"] = rs.cloud_speed;
            rj["taa"] = rs.taa_enabled;
            rj["taa_blend"] = rs.taa_blend;
            rj["taa_variance_gamma"] = rs.taa_variance_gamma;
            rj["taa_sharpen"] = rs.taa_sharpen;
            rj["vrs"] = rs.vrs_enabled;
            if (rs.effect_tier != Render::EffectTier::Inherit)
                rj["quality_tier"] = Render::tierName(rs.effect_tier);
            // Do not bake the desktop Player's 1x default into a mobile package.
            // A floor or a budget alone does not opt out of adapting.
            const auto preset = engine.config().resolution_preset;
            const bool inherit = rs.inheritsResolution(preset);
            const auto policy = Render::ResolutionDefaults::forScene(preset, false);
            if (!inherit)
            {
                rj["dynamic_resolution"] = rs.dynamic_resolution;
                rj["render_scale"] = rs.render_scale;
            }
            if (!inherit || rs.resolution_floor_authored || rs.min_render_scale != policy.floor)
                rj["min_render_scale"] = rs.min_render_scale;
            if (!inherit || rs.resolution_budget_authored || rs.target_gpu_ms != policy.target_ms)
                rj["target_gpu_ms"] = rs.target_gpu_ms;
            rj["async_compute"] = rs.async_compute;
            rj["gpu_driven"] = rs.gpu_driven_enabled;
            rj["gpu_cull"] = rs.gpu_cull_enabled;
            rj["gpu_cull_freeze_camera"] = rs.gpu_cull_freeze_camera;
            rj["gpu_cull_max_distance"] = rs.gpu_cull_max_distance;
            rj["gpu_driven_min_batch"] = rs.gpu_driven_min_batch;
            rj["mesh_shader"] = rs.mesh_shader_enabled;
            rj["meshlet_frustum_cull"] = rs.meshlet_frustum_cull;
            rj["meshlet_cone_cull"] = rs.meshlet_cone_cull;
            rj["meshlet_freeze_cull"] = rs.meshlet_freeze_cull;
            rj["meshlet_debug_mode"] = rs.meshlet_debug_mode;
            {
                const Render::RenderSettings def{};
                if (rs.transparent_overdraw_view != def.transparent_overdraw_view)
                    rj["transparent_overdraw_view"] = rs.transparent_overdraw_view;
                if (rs.transparent_batch_coalescing != def.transparent_batch_coalescing)
                    rj["transparent_batch_coalescing"] = rs.transparent_batch_coalescing;
                if (rs.transparent_tight_billboards != def.transparent_tight_billboards)
                    rj["transparent_tight_billboards"] = rs.transparent_tight_billboards;
                if (rs.transparent_alpha_discard != def.transparent_alpha_discard)
                    rj["transparent_alpha_discard"] = rs.transparent_alpha_discard;
                if (rs.transparent_particle_resolution != def.transparent_particle_resolution)
                    rj["transparent_particle_resolution"] = Render::transparentResolutionName(rs.transparent_particle_resolution);
                if (rs.transparent_auto_half_res_fill != def.transparent_auto_half_res_fill)
                    rj["transparent_auto_half_res_fill"] = rs.transparent_auto_half_res_fill;
                if (rs.transparent_transmittance_cull != def.transparent_transmittance_cull)
                    rj["transparent_transmittance_cull"] = rs.transparent_transmittance_cull;
                if (rs.transparent_max_particle_screen_size != def.transparent_max_particle_screen_size)
                    rj["transparent_max_particle_screen_size"] = rs.transparent_max_particle_screen_size;
                if (rs.transparent_overdraw_budget != def.transparent_overdraw_budget)
                    rj["transparent_overdraw_budget"] = rs.transparent_overdraw_budget;
            }
            rj["ssao"] = rs.fg_ssao;
            rj["ssao_intensity"] = rs.ssao_intensity;
            rj["ssao_radius"] = rs.ssao_radius;
            rj["bloom"] = rs.fg_bloom;
            rj["bloom_intensity"] = rs.bloom_intensity;
            rj["bloom_threshold"] = rs.bloom_threshold;
            rj["post_effect"] = Render::postEffectName(rs.post_effect);
            rj["post_params"] = Json::array({rs.post_params.x, rs.post_params.y, rs.post_params.z, rs.post_params.w});
            rj["post_tint"] = toJsonColor(rs.post_tint);
            doc["render"] = std::move(rj);

            if (engine.hasPhysics())
            {
                const Physics::PhysicsSettings &ps = engine.physics().settings();
                Json pj;
                pj["enabled"] = ps.enabled;
                pj["backend"] = ps.backend == Physics::Backend::Jolt ? "jolt" : "builtin";
                pj["gravity"] = toJsonVec3(ps.gravity);
                pj["fixed_timestep"] = ps.fixed_timestep;
                pj["iterations"] = ps.solver_iterations;
                pj["sleeping"] = ps.sleeping;
                pj["debug_draw"] = ps.debug_draw;
                doc["physics"] = std::move(pj);
            }

            if (engine.hasAudio())
            {
                Json aj;
                const std::string lp = engine.audio().busLayoutPath();
                if (!lp.empty()) aj["bus_layout"] = makeRelative(lp, asset_root);
                const std::string snap = engine.audio().activeSnapshotName();
                if (!snap.empty()) aj["active_snapshot"] = snap;
                if (!aj.empty()) doc["audio"] = std::move(aj);
            }

            std::vector<ECS::Entity> top_entities;
            for (ECS::Entity e : engine.world().entities())
                if (!isOwnedByActivePrefab(engine.world(), e)) top_entities.push_back(e);

            std::unordered_map<int32_t, std::string> exported;
            doc["materials"] = exportMaterialsForEntities(engine, top_entities, asset_root, exported, true);

            Json ents = Json::array();
            for (ECS::Entity e : top_entities)
                ents.push_back(serializeEntityToJson(engine, e, asset_root, exported, false));
            doc["entities"] = std::move(ents);
            return doc;
        }

        std::string saveToText(Engine &engine, const std::string &asset_root,
                               const std::string &scene_name, int indent)
        {
            return serializeScene(engine, asset_root, scene_name).dump(indent);
        }

        Json exportMaterialsForEntities(Engine &engine, const std::vector<ECS::Entity> &entities,
                                        const std::string &asset_root,
                                        std::unordered_map<int32_t, std::string> &exported,
                                        bool include_scope_materials)
        {
            Json mats = Json::array();
            const Render::RenderScene &rscene = engine.render().scene();
            std::vector<int32_t> indices;
            const ECS::World &world = engine.world();
            for (ECS::Entity e : entities)
            {
                if (const auto *mesh = world.getComponent<ECS::MeshComponent>(e))
                {
                    if (mesh->material_overrides.empty()) continue;
                    const auto index = mesh->material_overrides.front();
                    if (index >= 0) indices.push_back(index);
                }
            }
            std::sort(indices.begin(), indices.end());
            indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
            const size_t used = indices.size();
            if (include_scope_materials)
                for (size_t i = rscene.materialScopeBegin(); i < rscene.materialCount(); ++i)
                    indices.push_back(int32_t(i));
            std::unordered_set<std::string> names;
            for (size_t n = 0; n < indices.size(); ++n)
            {
                const auto i = indices[n];
                const Render::Material *m = rscene.material(i);
                if (!m || m->name == "default" || exported.count(i)) continue;
                bool is_embedded_glb_mat = false;
                for (size_t s_idx = 0; s_idx < sizeof(m->slots) / sizeof(m->slots[0]); ++s_idx)
                {
                    if (m->slots[s_idx].source.find(":embedded:") != std::string::npos)
                    {
                        is_embedded_glb_mat = true;
                        break;
                    }
                }
                if (is_embedded_glb_mat) continue;
                std::string name = m->name;
                if (!names.insert(name).second)
                {
                    if (n >= used) continue;
                    // Same display name, distinct live overrides: give each a
                    // stable JSON reference without mutating the GPU library.
                    for (size_t suffix = 2; ; ++suffix)
                    {
                        name = m->name + "_" + std::to_string(suffix);
                        if (names.insert(name).second) break;
                    }
                }
                exported.emplace(i, name);
                Json mj;
                mj["name"] = name;
                if (m->graph()) mj["graph"] = m->graph()->graph.serialize();
                mj["shading"] = shadingToName(m->shading);
                mj["blend"] = blendToName(m->blend);
                mj["cull"] = cullToName(m->cull);
                mj["base_color"] = toJsonColor(m->base_color);
                mj["metallic"] = m->metallic;
                mj["roughness"] = m->roughness;
                mj["clearcoat"] = m->clearcoat;
                mj["clearcoat_roughness"] = m->clearcoat_roughness;
                mj["transmission"] = m->transmission;
                writeSurfaceFx(mj, m->fx);
                mj["ior"] = m->ior;
                mj["anisotropy"] = m->anisotropy;
                mj["anisotropy_rotation"] = m->anisotropy_rotation;
                mj["transmission_thickness"] = m->transmission_thickness;
                mj["emissive"] = toJsonColor(m->emissive);
                mj["emissive_strength"] = m->emissive_strength;
                mj["normal_scale"] = m->normal_scale;
                mj["occlusion_strength"] = m->occlusion_strength;
                mj["alpha_cutoff"] = m->alpha_cutoff;
                mj["subsurface"] = m->subsurface;
                mj["subsurface_color"] = toJsonColor(m->subsurface_color);
                if (m->coat_normal_scale != 1.f) mj["coat_normal_scale"] = m->coat_normal_scale;
                if (m->extension_uv1) mj["extension_uv1"] = m->extension_uv1;
                if (m->attenuation_distance > 0.f)
                {
                    mj["attenuation_distance"] = m->attenuation_distance;
                    mj["attenuation_color"] = toJsonColor(m->attenuation_color);
                }
                mj["sheen"] = m->sheen;
                mj["sheen_roughness"] = m->sheen_roughness;
                mj["sheen_color"] = toJsonColor(m->sheen_color);
                mj["thickness"] = m->thickness;
                mj["uv_scale"] = toJsonVec2(m->uv_scale);
                mj["uv_offset"] = toJsonVec2(m->uv_offset);
                mj["double_sided"] = m->double_sided;
                mj["depth_test"] = m->depth_test;
                mj["depth_write"] = m->depth_write;
                Json texs = Json::object();
                for (size_t s_idx = 0; s_idx < sizeof(m->slots) / sizeof(m->slots[0]); ++s_idx)
                {
                    const auto &slot = m->slots[s_idx];
                    if (slot.enabled && !slot.source.empty() &&
                        slot.source.find(":embedded:") == std::string::npos && slot.source.rfind("embedded:", 0) != 0 &&
                        slot.source.rfind("rt:", 0) != 0)
                    {
                        texs[Render::textureSlotName((Render::TextureSlot)s_idx)] =
                            makeRelative(slot.source, asset_root);
                    }
                }
                if (!texs.empty()) mj["textures"] = std::move(texs);
                mats.push_back(std::move(mj));
            }
            return mats;
        }

        Json serializeEntityToJson(Engine &engine, ECS::Entity e, const std::string &asset_root,
                                   const std::unordered_map<int32_t, std::string> &exported,
                                   bool omit_self_prefab, const std::string *parent_name_override)
        {
            ECS::World &world = engine.world();
            const Render::RenderScene &rscene = engine.render().scene();
                Json ej;
                ej["name"] = world.entityName(e);
                ECS::Entity parent = world.parentOf(e);
                if (parent_name_override)
                {
                    if (!parent_name_override->empty()) ej["parent"] = *parent_name_override;
                }
                else if (parent.valid())
                {
                    ej["parent"] = world.entityName(parent);
                }

                if (!omit_self_prefab)
                {
                    if (const auto *pi = world.getComponent<ECS::PrefabInstanceComponent>(e);
                        pi && !pi->source.empty())
                    {
                        Json pj = {{"source", makeRelative(pi->source, asset_root)}};
                        const Json ov = computePrefabOverrides(engine, e, asset_root);
                        if (ov.is_object() && !ov.empty()) pj["overrides"] = ov;
                        ej["prefab"] = std::move(pj);
                        return ej;
                    }
                }

                if (const auto *t = world.getComponent<ECS::TransformComponent>(e))
                {
                    Json tj;
                    tj["position"] = toJsonVec3(t->position);
                    tj["rotation"] = toJsonQuat(t->rotation);
                    tj["scale"] = toJsonVec3(t->scale);
                    ej["transform"] = std::move(tj);
                }

                if (const auto *mc = world.getComponent<ECS::MeshComponent>(e))
                {
                    if (mc->source_kind == "model" && !mc->source_path.empty())
                    {
                        ej["mesh"] = Json{{"model", makeRelative(mc->source_path, asset_root)}};
                        if (!mc->fallback_model.empty())
                            ej["mesh"]["fallback_model"] = makeRelative(mc->fallback_model, asset_root);
                    }
                    else if (!mc->source_kind.empty())
                    {
                        ej["mesh"] = Json{{"kind", mc->source_kind},
                                          {"size", mc->procedural_size},
                                          {"detail", mc->procedural_detail}};
                    }
                    else if (mc->model && !mc->model->source_path.empty())
                    {
                        ej["mesh"] = Json{{"model", makeRelative(mc->model->source_path, asset_root)}};
                    }
                    if (ej.contains("mesh") && !mc->visible) ej["mesh"]["visible"] = false;
                    if (!mc->material_overrides.empty() && mc->material_overrides[0] >= 0)
                    {
                        const auto i = mc->material_overrides.front();
                        if (auto it = exported.find(i); it != exported.end()) ej["material"] = it->second;
                        else if (const Render::Material *mat = rscene.material(i))
                            ej["material"] = mat->name;
                    }
                }

                Json comps = Json::object();
                if (const auto *sk = world.getComponent<ECS::SkeletonComponent>(e))
                    if (const auto *mesh = world.getComponent<ECS::MeshComponent>(e))
                        if (sk->initialized && sk->model == mesh->model) comps["skeleton"] = skeletonSettings(*sk);
                if (const auto *cam = world.getComponent<ECS::CameraComponent>(e))
                {
                    comps["camera"] = Json{{"fov", cam->fov_degrees},
                                           {"near", cam->near_plane},
                                           {"far", cam->far_plane},
                                           {"orthographic", cam->orthographic},
                                           {"ortho_size", cam->ortho_size},
                                           {"active", cam->active},
                                           {"clear_color", toJsonColor(cam->clear_color)}};
                }
                if (const auto *ctrl = world.getComponent<ECS::CameraControllerComponent>(e))
                {
                    const char *mode = ctrl->mode == ECS::CameraControllerComponent::Mode::Fly ? "fly"
                                       : ctrl->mode == ECS::CameraControllerComponent::Mode::None ? "none" : "orbit";
                    comps["controller"] = Json{{"mode", mode},
                                               {"target", toJsonVec3(ctrl->orbit_target)},
                                               {"distance", ctrl->orbit_distance},
                                               {"yaw", ctrl->orbit_yaw_degrees},
                                               {"pitch", ctrl->orbit_pitch_degrees},
                                               {"move_speed", ctrl->move_speed}};
                }
                if (const auto *light = world.getComponent<ECS::LightComponent>(e))
                {
                    const char *ltype = light->type == ECS::LightType::Point ? "point"
                                        : light->type == ECS::LightType::Spot ? "spot" : "directional";
                    comps["light"] = Json{{"type", ltype},
                                          {"color", toJsonColor(light->color)},
                                          {"intensity", light->intensity},
                                          {"range", light->range},
                                          {"inner_angle", light->spot_inner_degrees},
                                          {"outer_angle", light->spot_outer_degrees},
                                          {"cast_shadow", light->cast_shadow},
                                          {"active", light->active}};
                }
                if (const auto *env = world.getComponent<ECS::EnvironmentComponent>(e))
                {
                    comps["environment"] = Json{{"hdr", makeRelative(env->hdr_equirect_path, asset_root)},
                                                {"intensity", env->env_intensity},
                                                {"rotation", env->env_rotation_degrees},
                                                {"skybox", env->show_skybox},
                                                {"ibl", env->use_ibl}};
                }
                if (const auto *rb = world.getComponent<ECS::RigidBodyComponent>(e))
                {
                    comps["rigidbody"] = Json{{"type", bodyTypeToName(rb->type)},
                                              {"mass", rb->mass},
                                              {"restitution", rb->restitution},
                                              {"friction", rb->friction},
                                              {"linear_damping", rb->linear_damping},
                                              {"angular_damping", rb->angular_damping},
                                              {"gravity_scale", rb->gravity_scale},
                                              {"use_gravity", rb->use_gravity},
                                              {"linear_velocity", toJsonVec3(rb->linear_velocity)},
                                              {"angular_velocity", toJsonVec3(rb->angular_velocity)},
                                              {"allow_sleep", rb->allow_sleep}};
                }
                if (const auto *col = world.getComponent<ECS::ColliderComponent>(e))
                {
                    comps["collider"] = Json{{"shape", shapeToName(col->shape)},
                                             {"half_extents", toJsonVec3(col->half_extents)},
                                             {"radius", col->radius},
                                             {"height", col->height},
                                             {"center", toJsonVec3(col->center)},
                                             {"is_trigger", col->is_trigger},
                                             {"debug_draw", col->debug_draw}};
                }
                if (const auto *hinge = world.getComponent<ECS::HingeJointComponent>(e))
                {
                    comps["hinge"] = Json{{"other", (int64_t)hinge->other},
                                          {"anchor", toJsonVec3(hinge->anchor)},
                                          {"axis", toJsonVec3(hinge->axis)},
                                          {"enable_limit", hinge->enable_limit},
                                          {"min_angle", hinge->min_angle_degrees},
                                          {"max_angle", hinge->max_angle_degrees},
                                          {"enable_motor", hinge->enable_motor},
                                          {"motor_speed", hinge->motor_speed},
                                          {"motor_force", hinge->motor_force}};
                }
                if (const auto *pe = world.getComponent<ECS::ParticleEmitterComponent>(e))
                {
                    try
                    {
                        Json pej = Json::parse(Particles::saveEmitterConfig(*pe, 0));
                        if (pej.contains("texture") && pej["texture"].is_string())
                        {
                            const std::string tpath = pej["texture"].get<std::string>();
                            if (!tpath.empty() && tpath.rfind("builtin:", 0) != 0 && tpath.rfind("rt:", 0) != 0)
                                pej["texture"] = makeRelative(tpath, asset_root);
                        }
                        if (pej.contains("vfx_asset") && pej["vfx_asset"].is_string())
                        {
                            const std::string vpath = pej["vfx_asset"].get<std::string>();
                            if (!vpath.empty()) pej["vfx_asset"] = makeRelative(vpath, asset_root);
                        }
                        comps["particle_emitter"] = std::move(pej);
                    }
                    catch (...)
                    {
                    }
                }
                if (const auto *trail = world.getComponent<ECS::TrailRendererComponent>(e))
                {
                    try
                    {
                        Json trj = Json::parse(Particles::saveTrailConfig(*trail, 0));
                        if (trj.contains("texture") && trj["texture"].is_string())
                        {
                            const std::string tpath = trj["texture"].get<std::string>();
                            if (!tpath.empty() && tpath.rfind("builtin:", 0) != 0 && tpath.rfind("rt:", 0) != 0)
                                trj["texture"] = makeRelative(tpath, asset_root);
                        }
                        comps["trail_renderer"] = std::move(trj);
                    }
                    catch (...)
                    {
                    }
                }
                if (const auto *at = world.getComponent<ECS::AnimationTreeComponent>(e))
                {
                    try
                    {
                        Json atj = Json::parse(Animation::treeToJson(at->tree, 0));
                        atj["enabled"] = at->enabled;
                        atj["graph"] = at->tree.graph_asset.empty()
                            ? std::string()
                            : makeRelative(at->tree.graph_asset, asset_root);
                        comps["animation_tree"] = std::move(atj);
                    }
                    catch (...)
                    {
                    }
                }
                if (const auto *ap = world.getComponent<ECS::AnimationPlayerComponent>(e))
                {
                    Json clips_arr = Json::array();
                    for (const std::string &cp : ap->clip_assets)
                        if (!cp.empty()) clips_arr.push_back(makeRelative(cp, asset_root));
                    comps["animation_player"] = Json{
                        {"enabled", ap->enabled},
                        {"auto_play", ap->auto_play},
                        {"initial_clip", ap->initial_clip},
                        {"speed", ap->player.speed()},
                        {"apply_root_motion", ap->apply_root_motion},
                        {"clips", std::move(clips_arr)}
                    };
                }
                if (const auto *gs = world.getComponent<ECS::GaussianSplatComponent>(e))
                {
                    comps["gaussian_splat"] = *gs;
                    comps["gaussian_splat"]["path"] = makeRelative(gs->source_path, asset_root);
                }
                if (const auto *terrain = world.getComponent<ECS::Terrain3DComponent>(e))
                    comps["terrain3d"] = *terrain;
                if (const auto *nm = world.getComponent<ECS::NavMeshVolumeComponent>(e))
                {
                    comps["nav_mesh"] = *nm;
                    if (!nm->navmesh_asset.empty()) comps["nav_mesh"]["navmesh_asset"] = makeRelative(nm->navmesh_asset, asset_root);
                }
                if (const auto *no = world.getComponent<ECS::NavObstacleComponent>(e))
                    comps["nav_obstacle"] = *no;
                if (const auto *na = world.getComponent<ECS::NavAgentComponent>(e))
                    comps["nav_agent"] = *na;
                if (const auto *bt = world.getComponent<ECS::BehaviorTreeComponent>(e))
                {
                    try
                    {
                        Json btj = Json::parse(Navigation::btToJson(bt->tree, 0));
                        btj["enabled"] = bt->enabled;
                        btj["active"] = bt->active;
                        btj["tick_interval"] = bt->tick_interval;
                        btj["tree"] = bt->tree_asset.empty() ? std::string() : makeRelative(bt->tree_asset, asset_root);
                        comps["behavior_tree"] = std::move(btj);
                    }
                    catch (...)
                    {
                    }
                }
                if (const auto *map = world.getComponent<ECS::TileMapComponent>(e))
                {
                    comps["tilemap"] = *map;
                    if (!map->texture.empty()) comps["tilemap"]["texture"] = makeRelative(map->texture, asset_root);
                }
                if (const auto *body = world.getComponent<ECS::Body2DComponent>(e))
                {
                    comps["physics2d"] = *body;
                    if (!body->texture.empty()) comps["physics2d"]["texture"] = makeRelative(body->texture, asset_root);
                }
                if (const auto *camera = world.getComponent<ECS::Camera2DComponent>(e))
                    comps["camera2d"] = *camera;
                if (const auto *capture = world.getComponent<ECS::CameraCaptureComponent>(e))
                    comps["camera_capture"] = *capture;
                if (const auto *face = world.getComponent<ECS::FaceTrackerComponent>(e))
                    comps["face_tracker"] = *face;
                if (const auto *hand = world.getComponent<ECS::HandTrackerComponent>(e))
                    comps["hand_tracker"] = *hand;
                if (const auto *uil = world.getComponent<ECS::UILayoutComponent>(e))
                    comps["ui_layout"] = *uil;
                if (const auto *uiw = world.getComponent<ECS::UIWidgetComponent>(e))
                {
                    comps["ui_widget"] = *uiw;
                    if (!uiw->texture.empty()) comps["ui_widget"]["texture"] = makeRelative(uiw->texture, asset_root);
                }
                if (const auto *sp = world.getComponent<ECS::SpriteAnimationComponent>(e))
                {
                    const std::string sp_tex = (sp->texture.rfind("builtin:", 0) == 0 || sp->texture.rfind("rt:", 0) == 0)
                                                   ? sp->texture
                                                   : makeRelative(sp->texture, asset_root);
                    const std::string sp_seq = sp->sequence.empty()
                                                   ? std::string()
                                                   : makeRelative(sp->sequence, asset_root);
                    // A cursor differing from its last tick is a pending explicit edit, even at zero.
                    const uint32_t frame = sp->frame_id != sp->last_frame_id ? sp->frame_id :
                                           sp->frame != sp->last_frame ? sp->frame : sp->initial_frame;
                    Json sj = Json{{"texture", sp_tex},
                                   {"sequence", sp_seq},
                                   {"columns", sp->columns},
                                   {"rows", sp->rows},
                                   {"frame_count", sp->frame_count},
                                   {"fps", sp->fps},
                                   {"speed", sp->speed},
                                   {"play_mode", ECS::spritePlayModeName(sp->play_mode)},
                                   {"loop", sp->loop},
                                   {"playing", sp->playing},
                                   {"screen_space", sp->screen_space},
                                   {"size", sp->size},
                                   {"rotation_degrees", sp->rotation_degrees},
                                   {"z_index", sp->z_index},
                                   {"screen_position", toJsonVec3(sp->screen_position)},
                                   {"tint", toJsonColor(sp->tint)},
                                   {"depth_test", sp->depth_test},
                                   {"billboard", sp->billboard},
                                   {"visible", sp->visible},
                                   {"flip_h", sp->flip_h},
                                   {"flip_v", sp->flip_v},
                                   {"start_frame", sp->start_frame},
                                   {"end_frame", sp->end_frame},
                                   {"frame", frame}};
                    if (sp->fps < 0) sj.erase("fps");
                    if (sp->use_sequence_loop)
                    {
                        sj.erase("loop");
                        sj.erase("play_mode");
                    }
                    else if (!sp->loop && sp->play_mode == ECS::SpritePlayMode::Loop)
                        sj["play_mode"] = "once";
                    comps["sprite"] = std::move(sj);
                }
                if (const auto *vid = world.getComponent<ECS::VideoComponent>(e))
                {
                    const std::string vpath = (vid->path.rfind("builtin:", 0) == 0 ||
                                               vid->path.rfind("ext://", 0) == 0)
                                                  ? vid->path
                                                  : makeRelative(vid->path, asset_root);
                    const std::string vposter = (vid->poster.rfind("builtin:", 0) == 0 ||
                                                  vid->poster.rfind("rt:", 0) == 0)
                                                    ? vid->poster
                                                    : makeRelative(vid->poster, asset_root);
                    Json vj = Json{{"path", vpath},
                                   {"poster", vposter},
                                   {"autoplay", vid->autoplay},
                                   {"playing", vid->playing},
                                   {"loop", vid->loop},
                                   {"speed", vid->speed},
                                   {"audio_enabled", vid->audio_enabled},
                                   {"volume", vid->volume},
                                   {"bus", vid->bus},
                                   {"max_dimension", vid->max_dimension},
                                   {"frame", vid->frame_id != vid->last_frame_id ? vid->frame_id : vid->initial_frame},
                                   {"screen_space", vid->screen_space},
                                   {"size", vid->size},
                                   {"rotation_degrees", vid->rotation_degrees},
                                   {"z_index", vid->z_index},
                                   {"keep_aspect", vid->keep_aspect},
                                   {"screen_position", toJsonVec3(vid->screen_position)},
                                   {"tint", toJsonColor(vid->tint)},
                                   {"depth_test", vid->depth_test},
                                   {"billboard", vid->billboard},
                                   {"visible", vid->visible},
                                   {"flip_h", vid->flip_h},
                                   {"flip_v", vid->flip_v}};
                    comps["video"] = std::move(vj);
                }
                if (const auto *l2 = world.getComponent<ECS::AudioListener2DComponent>(e))
                {
                    comps["audio_listener_2d"] = Json{{"current", l2->current}, {"pan_range", l2->pan_range}};
                }
                if (const auto *l3 = world.getComponent<ECS::AudioListener3DComponent>(e))
                {
                    comps["audio_listener_3d"] = Json{{"current", l3->current}};
                }
                if (const auto *ap = world.getComponent<ECS::AudioStreamPlayerComponent>(e))
                {
                    comps["audio_player"] = Json{
                        {"stream", makeRelative(ap->stream_path, asset_root)},
                        {"bus", ap->bus},
                        {"volume_db", ap->volume_db},
                        {"pitch_scale", ap->pitch_scale},
                        {"pan", ap->pan},
                        {"autoplay", ap->autoplay},
                        {"loop", ap->loop}};
                }
                if (const auto *ap2 = world.getComponent<ECS::AudioStreamPlayer2DComponent>(e))
                {
                    comps["audio_player_2d"] = Json{
                        {"stream", makeRelative(ap2->stream_path, asset_root)},
                        {"bus", ap2->bus},
                        {"volume_db", ap2->volume_db},
                        {"pitch_scale", ap2->pitch_scale},
                        {"max_distance", ap2->max_distance},
                        {"attenuation", ap2->attenuation},
                        {"panning_strength", ap2->panning_strength},
                        {"autoplay", ap2->autoplay},
                        {"loop", ap2->loop}};
                }
                if (const auto *ap3 = world.getComponent<ECS::AudioStreamPlayer3DComponent>(e))
                {
                    const char *att_name =
                        ap3->attenuation_model == Audio::AttenuationModel::InverseSquareDistance ? "inverse_square"
                        : ap3->attenuation_model == Audio::AttenuationModel::Logarithmic ? "logarithmic"
                        : ap3->attenuation_model == Audio::AttenuationModel::Disabled ? "disabled" : "inverse";
                    const char *dop_name =
                        ap3->doppler_tracking == Audio::DopplerTracking::Disabled ? "disabled"
                        : ap3->doppler_tracking == Audio::DopplerTracking::PhysicsStep ? "physics" : "idle";
                    comps["audio_player_3d"] = Json{
                        {"stream", makeRelative(ap3->stream_path, asset_root)},
                        {"bus", ap3->bus},
                        {"volume_db", ap3->volume_db},
                        {"pitch_scale", ap3->pitch_scale},
                        {"attenuation_model", att_name},
                        {"unit_size", ap3->unit_size},
                        {"max_db", ap3->max_db},
                        {"max_distance", ap3->max_distance},
                        {"panning_strength", ap3->panning_strength},
                        {"attenuation_exponent", ap3->attenuation_exponent},
                        {"emission_angle_enabled", ap3->emission_angle_enabled},
                        {"emission_angle_degrees", ap3->emission_angle_degrees},
                        {"emission_angle_filter_attenuation_db", ap3->emission_angle_filter_attenuation_db},
                        {"attenuation_filter_cutoff_hz", ap3->attenuation_filter_cutoff_hz},
                        {"attenuation_filter_db", ap3->attenuation_filter_db},
                        {"doppler_tracking", dop_name},
                        {"doppler_scale", ap3->doppler_scale},
                        {"occlusion_enabled", ap3->occlusion_enabled},
                        {"occlusion_damp_db", ap3->occlusion_damp_db},
                        {"occlusion_cutoff_hz", ap3->occlusion_cutoff_hz},
                        {"occlusion_smoothing", ap3->occlusion_smoothing},
                        {"reverb_send_scale", ap3->reverb_send_scale},
                        {"debug_draw", ap3->debug_draw},
                        {"autoplay", ap3->autoplay},
                        {"loop", ap3->loop}};
                }
                if (const auto *sync = world.getComponent<ECS::MultiplayerSyncComponent>(e))
                    comps["multiplayer_sync"] = Json{{"network_id", sync->network_id}, {"smooth_ms", sync->smooth_ms}};
                if (const auto *rz = world.getComponent<ECS::AudioReverbZoneComponent>(e))
                {
                    comps["audio_reverb_zone"] = Json{
                        {"enabled", rz->enabled},
                        {"shape", Audio::reverbZoneShapeName(rz->shape)},
                        {"radius", rz->radius},
                        {"half_extents", toJsonVec3(rz->half_extents)},
                        {"blend_distance", rz->blend_distance},
                        {"reverb_bus", rz->reverb_bus},
                        {"send_level", rz->send_level},
                        {"override_bus_reverb", rz->override_bus_reverb},
                        {"room_size", rz->room_size},
                        {"damping", rz->damping},
                        {"wet", rz->wet},
                        {"spread", rz->spread},
                        {"priority", rz->priority},
                        {"debug_draw", rz->debug_draw}};
                }
                if (const auto *ar = world.getComponent<ECS::AudioReactiveComponent>(e))
                {
                    const char *band_name =
                        ar->band == Audio::ReactiveBand::Full ? "full"
                        : ar->band == Audio::ReactiveBand::SubBass ? "sub_bass"
                        : ar->band == Audio::ReactiveBand::LowMid ? "low_mid"
                        : ar->band == Audio::ReactiveBand::Mid ? "mid"
                        : ar->band == Audio::ReactiveBand::HighMid ? "high_mid"
                        : ar->band == Audio::ReactiveBand::Treble ? "treble" : "bass";
                    comps["audio_reactive"] = Json{
                        {"enabled", ar->enabled},
                        {"bus", ar->bus},
                        {"band", band_name},
                        {"gain", ar->gain},
                        {"smoothing", ar->smoothing},
                        {"drive_particles", ar->drive_particles},
                        {"base_emission_rate", ar->base_emission_rate},
                        {"reactive_emission_rate", ar->reactive_emission_rate},
                        {"modulate_color", ar->modulate_color},
                        {"idle_color", toJsonColor(ar->idle_color)},
                        {"peak_color", toJsonColor(ar->peak_color)},
                        {"burst_on_beat", ar->burst_on_beat},
                        {"beat_burst_count", ar->beat_burst_count},
                        {"drive_scale", ar->drive_scale},
                        {"base_scale", toJsonVec3(ar->base_scale)},
                        {"reactive_scale_add", toJsonVec3(ar->reactive_scale_add)}};
                }
                if (const auto *txt = world.getComponent<ECS::TextComponent>(e))
                {
                    comps["text"] = Json{{"text", txt->text},
                                         {"size", txt->size},
                                         {"color", toJsonColor(txt->color)},
                                         {"offset", toJsonVec3(txt->offset)},
                                         {"outline", txt->outline},
                                         {"outline_color", toJsonColor(txt->outline_color)},
                                         {"billboard", txt->billboard},
                                         {"screen_space", txt->screen_space},
                                         {"depth_test", txt->depth_test},
                                         {"visible", txt->visible}};
                }
                if (const auto *tag = world.getComponent<ECS::TagComponent>(e))
                {
                    comps["tag"] = Json{{"tag", tag->tag}, {"layer", tag->layer}};
                }
                if (const auto *sc = world.getComponent<ECS::ScriptComponent>(e))
                {
                    Json sj;
                    if (!sc->script_path.empty()) sj["path"] = makeRelative(sc->script_path, asset_root);
                    if (!sc->inline_code.empty()) sj["code"] = sc->inline_code;
                    sj["language"] = sc->language == ECS::ScriptLanguage::JavaScript ? "js" : "lua";
                    sj["enabled"] = sc->enabled;
                    comps["script"] = std::move(sj);
                }
                if (!comps.empty()) ej["components"] = std::move(comps);
                return ej;
        }

        bool validatePipelineForSave(Engine &engine, std::string *error)
        {
            if (!engine.render().settings().use_pipeline_graph) return true;
            auto graph = engine.render().pipelineGraph();
            graph.setSoloNode(0);
            return graph.compile(error);
        }

        bool saveToFile(Engine &engine, const std::string &scene_path, const std::string &asset_root,
                        const std::string &scene_name, std::string *error)
        {
            if (!validatePipelineForSave(engine, error)) return false;
            const auto doc = serializeScene(engine, asset_root, scene_name);
            // A valid in-memory tree can become cyclic when duplicate names
            // are resolved on reload. Never truncate a good file in that case.
            if (!validateEntityHierarchy(doc, error)) return false;
            const std::string content = doc.dump(2);
            std::ofstream out(scene_path, std::ios::binary | std::ios::trunc);
            if (!out.is_open())
            {
                if (error) *error = "cannot open file for writing: " + scene_path;
                return false;
            }
            out.write(content.data(), (std::streamsize)content.size());
            out.close();
            if (!out.good())
            {
                if (error) *error = "failed writing scene file: " + scene_path;
                return false;
            }
            GEN_LOG_INFO("[Scene] saved '%s' (%zu bytes)", scene_path.c_str(), content.size());
            return true;
        }

    } // namespace Scene
} // namespace Genesis
