/*
 * Genesis Render Editor - Dynamic ECS Component Registry & Mesh/Material helpers
 */
#include "scene/surface_fx_json.hpp"
#include "editor/core/component_registry.hpp"
#include "editor/core/editor_meta.hpp"
#include "renderer/material_graph.hpp"

#include "animation/animation_system.hpp"
#include "animation/animation_io.hpp"
#include "animation/skeleton.hpp"
#include "scene/skeleton_json.hpp"
#include "scene/gaussian_splat_json.hpp"
#include "scene/nav_json.hpp"
#include "navigation/bt_components.hpp"
#include "navigation/navigation_system.hpp"
#include "assets/asset_pipeline.hpp"
#include "particles/particle_system.hpp"
#include "scene/world_2d_json.hpp"
#include "scene/terrain_json.hpp"
#include "scene/ui_layout_json.hpp"
#include "scene/vision_json.hpp"
#include "scene/prefab.hpp"
#include "reflection/engine_bindings.hpp"

#include <algorithm>

namespace Genesis
{
    namespace Editor
    {
        namespace
        {
            using Json = nlohmann::json;

            Json jVec2(const Math::Vec2 &v) { return Json::array({v.x, v.y}); }
            Json jVec3(const Math::Vec3 &v) { return Json::array({v.x, v.y, v.z}); }
            Json jColor(const Math::Color &c) { return Json::array({c.r, c.g, c.b, c.a}); }

            uint32_t mediaInitialFrame(const Json &j)
            {
                const auto frame = j.value("initial_frame", j.value("frame_id", j.value("frame", int64_t(0))));
                return static_cast<uint32_t>(std::clamp<int64_t>(frame, 0, UINT32_MAX));
            }

            Math::Vec2 toVec2(const Json &j, const Math::Vec2 &fb = Math::Vec2(0.0f))
            {
                if (!j.is_array() || j.size() < 2) return fb;
                return Math::Vec2(j[0].get<float>(), j[1].get<float>());
            }
            Math::Vec3 toVec3(const Json &j, const Math::Vec3 &fb = Math::Vec3(0.0f))
            {
                if (!j.is_array() || j.size() < 3) return fb;
                return Math::Vec3(j[0].get<float>(), j[1].get<float>(), j[2].get<float>());
            }
            Math::Color toColor(const Json &j, const Math::Color &fb = Math::Color(1.0f, 1.0f, 1.0f, 1.0f))
            {
                if (!j.is_array() || j.size() < 3) return fb;
                return Math::Color(j[0].get<float>(), j[1].get<float>(), j[2].get<float>(),
                                   j.size() > 3 ? j[3].get<float>() : 1.0f);
            }

            std::string uniqueMaterialName(const Render::RenderScene &rscene, const std::string &stem)
            {
                const std::string base = (stem.empty() || stem == "default" || stem == "DefaultMaterial")
                                             ? "Mat_Object"
                                             : stem;
                if (!rscene.findMaterial(base)) return base;
                for (int i = 2; i < 10000; ++i)
                {
                    const std::string cand = base + "_" + std::to_string(i);
                    if (!rscene.findMaterial(cand)) return cand;
                }
                return base + "_unique";
            }

            Json serializeMaterialSnapshot(const Render::Material &m)
            {
                Json j;
                j["name"] = m.name;
                if (m.graph()) j["graph"] = m.graph()->graph.serialize();
                j["base_color"] = jColor(m.base_color);
                j["emissive"] = jColor(m.emissive);
                j["emissive_strength"] = m.emissive_strength;
                j["metallic"] = m.metallic;
                j["roughness"] = m.roughness;
                j["clearcoat"] = m.clearcoat;
                j["clearcoat_roughness"] = m.clearcoat_roughness;
                j["transmission"] = m.transmission;
                Scene::writeSurfaceFx(j, m.fx);
                j["ior"] = m.ior;
                j["anisotropy"] = m.anisotropy;
                j["anisotropy_rotation"] = m.anisotropy_rotation;
                j["transmission_thickness"] = m.transmission_thickness;
                j["normal_scale"] = m.normal_scale;
                j["occlusion_strength"] = m.occlusion_strength;
                j["subsurface"] = m.subsurface;
                j["subsurface_color"] = jColor(m.subsurface_color);
                j["coat_normal_scale"] = m.coat_normal_scale;
                j["attenuation_distance"] = m.attenuation_distance;
                j["attenuation_color"] = jColor(m.attenuation_color);
                j["extension_uv1"] = m.extension_uv1;
                j["sheen"] = m.sheen;
                j["sheen_roughness"] = m.sheen_roughness;
                j["sheen_color"] = jColor(m.sheen_color);
                j["alpha_cutoff"] = m.alpha_cutoff;
                j["uv_scale"] = jVec2(m.uv_scale);
                j["uv_offset"] = jVec2(m.uv_offset);
                j["shading"] = (int)m.shading;
                j["blend"] = (int)m.blend;
                j["cull"] = (int)m.cull;
                j["double_sided"] = m.double_sided;
                j["depth_test"] = m.depth_test;
                j["depth_write"] = m.depth_write;
                Json slots = Json::array();
                for (size_t i = 0; i < (size_t)Render::TextureSlot::Count; ++i)
                {
                    slots.push_back(Json{
                        {"source", m.slots[i].source},
                        {"enabled", m.slots[i].enabled},
                    });
                }
                j["slots"] = std::move(slots);
                return j;
            }

            void applyMaterialSnapshot(Render::Material &m, const Json &j)
            {
                std::string error;
                auto program = j.contains("graph") ? Render::loadMaterialGraph(j["graph"], error) : nullptr;
                if (!error.empty()) return;
                m.setGraph(std::move(program));
                m.base_color = toColor(j.value("base_color", Json::array()), m.base_color);
                m.emissive = toColor(j.value("emissive", Json::array()), m.emissive);
                m.emissive_strength = j.value("emissive_strength", m.emissive_strength);
                m.metallic = j.value("metallic", m.metallic);
                m.roughness = j.value("roughness", m.roughness);
                m.clearcoat = j.value("clearcoat", m.clearcoat);
                m.clearcoat_roughness = j.value("clearcoat_roughness", m.clearcoat_roughness);
                m.transmission = j.value("transmission", m.transmission);
                m.fx = Scene::readSurfaceFx(j);
                m.ior = j.value("ior", m.ior);
                m.anisotropy = j.value("anisotropy", m.anisotropy);
                m.anisotropy_rotation = j.value("anisotropy_rotation", m.anisotropy_rotation);
                m.transmission_thickness = j.value("transmission_thickness", m.transmission_thickness);
                m.normal_scale = j.value("normal_scale", m.normal_scale);
                m.occlusion_strength = j.value("occlusion_strength", m.occlusion_strength);
                m.subsurface = j.value("subsurface", m.subsurface);
                m.subsurface_color = toColor(j.value("subsurface_color", Json::array()), m.subsurface_color);
                m.coat_normal_scale = j.value("coat_normal_scale", m.coat_normal_scale);
                m.attenuation_distance = j.value("attenuation_distance", m.attenuation_distance);
                m.attenuation_color = toColor(j.value("attenuation_color", Json::array()), m.attenuation_color);
                m.extension_uv1 = j.value("extension_uv1", m.extension_uv1);
                m.sheen = j.value("sheen", m.sheen);
                m.sheen_roughness = j.value("sheen_roughness", m.sheen_roughness);
                m.sheen_color = toColor(j.value("sheen_color", Json::array()), m.sheen_color);
                m.alpha_cutoff = j.value("alpha_cutoff", m.alpha_cutoff);
                m.uv_scale = toVec2(j.value("uv_scale", Json::array()), m.uv_scale);
                m.uv_offset = toVec2(j.value("uv_offset", Json::array()), m.uv_offset);
                m.shading = (Render::MaterialShading)j.value("shading", (int)m.shading);
                m.blend = (Render::MaterialBlend)j.value("blend", (int)m.blend);
                m.cull = (Render::MaterialCull)j.value("cull", (int)m.cull);
                m.double_sided = j.value("double_sided", m.double_sided);
                m.depth_test = j.value("depth_test", m.depth_test);
                m.depth_write = j.value("depth_write", m.depth_write);
                if (j.contains("slots") && j["slots"].is_array())
                {
                    for (size_t i = 0; i < std::min(j["slots"].size(), (size_t)Render::TextureSlot::Count); ++i)
                    {
                        const Json &sj = j["slots"][i];
                        const std::string src = sj.value("source", std::string());
                        const auto slot = (Render::TextureSlot)i;
                        if (src.empty()) m.clearTexture(slot);
                        else if (src != m.textureSource(slot) && src.find(":embedded:") == std::string::npos &&
                                 src.rfind("embedded:", 0) != 0) m.setTexture(slot, src);
                        m.setTextureEnabled(slot, sj.value("enabled", true));
                    }
                }
                m.touch();
            }
        } // namespace

        bool usesModelMaterials(const ECS::MeshComponent &mesh)
        {
            return mesh.source_kind == "model" &&
                   std::none_of(mesh.material_overrides.begin(), mesh.material_overrides.end(),
                                [](int32_t index) { return index >= 0; });
        }

        static Render::MaterialPtr materialOverride(Engine &engine, ECS::Entity e)
        {
            const auto *mc = engine.world().getComponent<ECS::MeshComponent>(e);
            if (!mc || mc->material_overrides.empty()) return nullptr;
            return engine.render().scene().materialPtr(mc->material_overrides.front());
        }

        Render::MaterialPtr activeEntityMaterial(Engine &engine, ECS::Entity e, int32_t *out_index)
        {
            if (out_index) *out_index = -1;
            if (auto mat = materialOverride(engine, e))
            {
                if (out_index) *out_index = mat->index;
                return mat;
            }
            auto &rscene = engine.render().scene();
            // Follow the renderer's binding, not a document-wide name lookup:
            // different models can contain unrelated materials called "paint".
            const auto *binding = engine.render().binding(e);
            if (binding && !binding->mesh_indices.empty())
            {
                if (const auto *gpu = rscene.mesh(binding->mesh_indices.front()))
                {
                    if (out_index) *out_index = gpu->material_index;
                    return rscene.materialPtr(gpu->material_index);
                }
            }
            return nullptr;
        }

        Render::MaterialPtr assignEntityMaterial(Engine &engine, ECS::Entity e, int32_t material_index)
        {
            auto *mc = engine.world().getComponent<ECS::MeshComponent>(e);
            if (!mc) return nullptr;
            auto mat = engine.render().scene().materialPtr(material_index);
            if (!mat) return nullptr;
            const size_t submesh_count = (mc->model && !mc->model->meshes.empty()) ? mc->model->meshes.size() : 1;
            mc->material_overrides.assign(submesh_count, material_index);
            if (const auto *binding = engine.render().binding(e))
            {
                Render::RenderSystem::EntityMeshBinding updated = *binding;
                updated.material_overrides = mc->material_overrides;
                engine.render().bindEntityMeshes(updated);
            }
            return mat;
        }

        Render::MaterialPtr makeEntityMaterialUnique(Engine &engine, ECS::Entity e, const std::string &preferred_name)
        {
            auto *mc = engine.world().getComponent<ECS::MeshComponent>(e);
            if (!mc) return nullptr;
            auto &rscene = engine.render().scene();
            Render::MaterialPtr existing = activeEntityMaterial(engine, e);
            const std::string base = !preferred_name.empty() ? preferred_name : (engine.world().entityName(e) + "_Mat");
            const std::string uname = uniqueMaterialName(rscene, base);
            Render::MaterialPtr created = rscene.createMaterial(uname);
            if (existing)
            {
                created->copyFrom(*existing);
                created->name = uname;
            }
            else
            {
                created->base_color = Math::Color(0.76f, 0.78f, 0.82f, 1.0f);
                created->roughness = 0.48f;
                created->metallic = 0.05f;
            }
            created->touch();
            const int32_t idx = rscene.addMaterial(created);
            assignEntityMaterial(engine, e, idx);
            return created;
        }

        // Detach model-owned data only after a successful replacement. Keep
        // independent clips and do not mutate another player's shared library.
        static void detachModelRig(ECS::World &world, ECS::Entity e, const ModelData *replacement)
        {
            auto *sk = world.getComponent<ECS::SkeletonComponent>(e);
            if (!sk || !sk->model || sk->model.get() == replacement) return;
            auto *ap = world.getComponent<ECS::AnimationPlayerComponent>(e);
            if (ap && ap->library)
            {
                auto remaining = std::make_shared<Animation::AnimationLibrary>(*ap->library);
                for (const auto &clip : sk->model->animations)
                    if (clip && remaining->find(clip->name) == clip) remaining->remove(clip->name);
                if (auto *tree = world.getComponent<ECS::AnimationTreeComponent>(e))
                    tree->tree.setLibrary(remaining->size() ? remaining.get() : nullptr);
                if (!remaining->size() && ap->clip_assets.empty()) world.removeComponent<ECS::AnimationPlayerComponent>(e);
                else
                {
                    ap->library = std::move(remaining);
                    ap->player.setLibrary(ap->library.get());
                    if (!ap->library->contains(ap->player.currentClip())) ap->player.stop();
                    if (!ap->library->contains(ap->initial_clip)) ap->initial_clip.clear();
                    ap->player.setRestPose({});
                    ap->initialized = false;
                }
            }
            world.removeComponent<ECS::SkeletonComponent>(e);
        }

        bool setEntityPrimitiveMesh(Engine &engine, ECS::Entity e, const std::string &kind, float size, int detail)
        {
            if (!e.valid() || !engine.world().isAlive(e)) return false;
            Render::MaterialPtr mat = materialOverride(engine, e);
            if (!mat || mat->name == "default" || mat->name == "DefaultMaterial")
            {
                auto &rscene = engine.render().scene();
                const std::string uname = uniqueMaterialName(rscene, engine.world().entityName(e) + "_Mat");
                mat = rscene.createMaterial(uname);
                mat->base_color = Math::Color(0.74f, 0.77f, 0.84f, 1.0f);
                mat->roughness = 0.46f;
                mat->metallic = 0.05f;
                mat->touch();
            }

            bool was_visible = isVisibleInTree(engine.world(), e);
            bool cast_sh = true;
            bool recv_sh = true;
            if (const auto *old_mc = engine.world().getComponent<ECS::MeshComponent>(e))
            {
                cast_sh = old_mc->cast_shadow;
                recv_sh = old_mc->receive_shadow;
            }

            Reflect::MeshAssetPtr asset = Reflect::createMeshAsset(kind, size, detail);
            if (!asset) return false;
            if (!Reflect::attachMesh(e, asset, mat)) return false;
            detachModelRig(engine.world(), e, asset->model.get());
            if (auto *mc = engine.world().getComponent<ECS::MeshComponent>(e))
            {
                mc->visible = was_visible;
                mc->cast_shadow = cast_sh;
                mc->receive_shadow = recv_sh;
            }
            return true;
        }

        bool setEntityModelMesh(Engine &engine, ECS::Entity e, const std::string &model_path, bool preserve_override)
        {
            if (!e.valid() || !engine.world().isAlive(e) || model_path.empty()) return false;
            std::string resolved = model_path;
            if (engine.hasAssets())
                resolved = engine.assets().resolvePhysicalPath(model_path);

            Render::MaterialPtr prev_mat = preserve_override ? materialOverride(engine, e) : nullptr;
            Reflect::MeshAssetPtr asset = Reflect::loadMeshAsset(resolved);
            if (!asset) return false;
            // A null override preserves the complete imported PBR material,
            // including embedded maps and alpha mode, on every submesh.
            if (!Reflect::attachMesh(e, asset, prev_mat)) return false;
            detachModelRig(engine.world(), e, asset->model.get());
            if (asset->model && asset->model->needsPose())
            {
                Animation::SkeletonSystem::initializeSkeleton(engine.world(), e);
                if (engine.hasAnimation())
                    engine.animation().setupModel(engine.world(), e);
            }
            if (auto *mc = engine.world().getComponent<ECS::MeshComponent>(e))
            {
                mc->visible = isVisibleInTree(engine.world(), e);
                mc->source_kind = "model";
                mc->source_path = resolved;
            }
            return true;
        }

        void removeEntityMesh(Engine &engine, ECS::Entity e)
        {
            if (!e.valid() || !engine.world().isAlive(e)) return;
            Render::RenderSystem::EntityMeshBinding empty_binding;
            empty_binding.entity = e;
            engine.render().bindEntityMeshes(empty_binding);
            detachModelRig(engine.world(), e, nullptr);
            engine.world().removeComponent<ECS::MeshComponent>(e);
        }

        Json captureSpriteComponent(const Engine &eng, ECS::Entity e)
        {
            const auto *s = eng.world().getComponent<ECS::SpriteAnimationComponent>(e);
            if (!s) return Json();
            const uint32_t frame = s->frame_id != s->last_frame_id ? s->frame_id :
                                   s->frame != s->last_frame ? s->frame : s->initial_frame;
            return Json{{"texture", s->texture}, {"sequence", s->sequence},
                        {"columns", s->columns}, {"rows", s->rows},
                        {"frame_count", s->frame_count}, {"fps", s->fps},
                        {"speed", s->speed}, {"play_mode", (int)s->play_mode},
                        {"use_sequence_loop", s->use_sequence_loop},
                        {"loop", s->loop}, {"playing", s->playing},
                        {"screen_space", s->screen_space}, {"size", s->size},
                        {"rotation_degrees", s->rotation_degrees}, {"z_index", s->z_index},
                        {"screen_position", jVec3(s->screen_position)}, {"tint", jColor(s->tint)},
                        {"depth_test", s->depth_test}, {"billboard", s->billboard}, {"visible", s->visible},
                        {"flip_h", s->flip_h}, {"flip_v", s->flip_v},
                        {"start_frame", s->start_frame}, {"end_frame", s->end_frame},
                        {"frame_id", frame}};
        }

        void restoreSpriteComponent(Engine &eng, ECS::Entity e, const Json &j)
        {
            if (j.is_null()) return;
            ECS::SpriteAnimationComponent s;
            s.texture = j.value("texture", std::string("builtin:soft"));
            s.sequence = j.value("sequence", j.value("sequence_animation", std::string()));
            s.columns = j.value("columns", 1u);
            s.rows = j.value("rows", 1u);
            s.frame_count = j.value("frame_count", 1u);
            s.fps = j.value("fps", s.sequence.empty() ? 12.0f : -1.0f);
            s.speed = j.value("speed", 1.0f);
            if (j.contains("play_mode") && j["play_mode"].is_string())
            {
                ECS::SpritePlayMode mode;
                if (ECS::spritePlayModeFromName(j["play_mode"].get<std::string>(), mode)) s.play_mode = mode;
            }
            else if (j.contains("play_mode") && j["play_mode"].is_number_integer())
            {
                s.play_mode = (ECS::SpritePlayMode)std::clamp(j["play_mode"].get<int>(), 0, 3);
            }
            else if (j.contains("playmode") && j["playmode"].is_string())
            {
                ECS::SpritePlayMode mode;
                if (ECS::spritePlayModeFromName(j["playmode"].get<std::string>(), mode)) s.play_mode = mode;
            }
            s.use_sequence_loop = j.value("use_sequence_loop", !s.sequence.empty() &&
                !j.contains("loop") && !j.contains("play_mode") && !j.contains("playmode"));
            s.loop = j.value("loop", s.play_mode == ECS::SpritePlayMode::Loop);
            s.playing = j.value("playing", true);
            s.screen_space = j.value("screen_space", false);
            s.size = j.value("size", 1.2f);
            s.rotation_degrees = j.value("rotation_degrees", 0.f);
            s.z_index = j.value("z_index", 0);
            s.screen_position = toVec3(j.value("screen_position", Json::array()), s.screen_position);
            s.tint = toColor(j.value("tint", Json::array()), s.tint);
            s.depth_test = j.value("depth_test", false);
            s.billboard = j.value("billboard", true);
            s.visible = j.value("visible", true);
            s.flip_h = j.value("flip_h", false);
            s.flip_v = j.value("flip_v", false);
            s.start_frame = j.value("start_frame", 0u);
            s.end_frame = j.value("end_frame", 0u);
            s.initial_frame = mediaInitialFrame(j);
            s.frame = s.frame_id = s.last_frame = s.last_frame_id = s.initial_frame;
            s.tree_visible = isVisibleInTree(eng.world(), e);
            eng.world().addComponent<ECS::SpriteAnimationComponent>(e, s);
        }

        template<class T, bool HasTreeVisibility = true>
        static ComponentDescriptor worldComponent(const char *id, const char *description, const char *category = "2D & UI")
        {
            return {id, T::kComponentName, category, description,
                [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<T>(e); },
                [](Engine &eng, ECS::Entity e) {
                    if constexpr (HasTreeVisibility)
                        eng.world().addComponent<T>(e).tree_visible = isVisibleInTree(eng.world(), e);
                    else
                        eng.world().addComponent<T>(e);
                },
                [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<T>(e); },
                [](const Engine &eng, ECS::Entity e) -> Json {
                    if (const auto *c = eng.world().getComponent<T>(e)) return *c;
                    return nullptr;
                },
                [](Engine &eng, ECS::Entity e, const Json &j) {
                    auto value = j.get<T>();
                    if constexpr (HasTreeVisibility) value.tree_visible = isVisibleInTree(eng.world(), e);
                    eng.world().addComponent<T>(e, std::move(value));
                }};
        }

        const std::vector<ComponentDescriptor> &allComponentDescriptors()
        {
            static const std::vector<ComponentDescriptor> kRegistry = []() {
                std::vector<ComponentDescriptor> list;
                list.push_back(worldComponent<ECS::UILayoutComponent>("ui_layout", "Responsive 2D anchor, flex, grid or scroll container."));
                list.push_back({
                    "ui_widget", ECS::UIWidgetComponent::kComponentName, "2D & UI",
                    "Interactive 2D UI widget (panel, label, button, image, progress, toggle, slider, input).",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::UIWidgetComponent>(e); },
                    [](Engine &eng, ECS::Entity e) { eng.world().addComponent<ECS::UIWidgetComponent>(e); },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::UIWidgetComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        if (const auto *c = eng.world().getComponent<ECS::UIWidgetComponent>(e)) return *c;
                        return nullptr;
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        eng.world().addComponent<ECS::UIWidgetComponent>(e, j.get<ECS::UIWidgetComponent>());
                    }});
                list.push_back({
                    "prefab", ECS::PrefabInstanceComponent::kComponentName, "Metadata",
                    "Links this node to a reusable .prefab.json asset with per-instance overrides.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::PrefabInstanceComponent>(e); },
                    [](Engine &eng, ECS::Entity e) { eng.world().addComponent<ECS::PrefabInstanceComponent>(e); },
                    [](Engine &eng, ECS::Entity e) { Scene::unpackPrefab(eng.world(), e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        if (const auto *p = eng.world().getComponent<ECS::PrefabInstanceComponent>(e))
                            return Json{{"source", p->source}, {"overrides", p->overrides}};
                        return nullptr;
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        ECS::PrefabInstanceComponent p;
                        if (j.is_object())
                        {
                            p.source = j.value("source", std::string());
                            if (j.contains("overrides") && j["overrides"].is_object()) p.overrides = j["overrides"];
                        }
                        eng.world().addComponent<ECS::PrefabInstanceComponent>(e, p);
                    }});
                list.push_back(worldComponent<ECS::Terrain3DComponent>("terrain3d", "Stream terrain around the main camera with vegetation and Jolt collision.", "Rendering"));
                list.push_back(worldComponent<ECS::TileMapComponent>("tilemap", "Paintable tile atlas with optional solid cells."));
                list.push_back(worldComponent<ECS::Camera2DComponent>("camera2d", "World camera with target tracking and bounds."));
                list.push_back(worldComponent<ECS::Body2DComponent>("physics2d", "Static or dynamic box with sprite and sensor support."));
                list.push_back(worldComponent<ECS::CameraCaptureComponent>("camera_capture",
                    "Request camera input and an optional background during play.", "Vision & Interaction"));
                list.push_back(worldComponent<ECS::FaceTrackerComponent, false>("face_tracker",
                    "Track facial landmarks, expressions and mouth position.", "Vision & Interaction"));
                list.push_back(worldComponent<ECS::HandTrackerComponent, false>("hand_tracker",
                    "Track hand gestures, fingertips and motion.", "Vision & Interaction"));

                // 1. MeshComponent (+ Material)
                list.push_back({
                    "mesh", "MeshInstance3D", "Rendering",
                    "3D primitive (Sphere/Box/Plane/Torus/Cylinder/Capsule) or imported GLB/glTF/OBJ mesh with PBR material.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::MeshComponent>(e); },
                    [](Engine &eng, ECS::Entity e) { setEntityPrimitiveMesh(eng, e, "box", 1.0f, 32); },
                    [](Engine &eng, ECS::Entity e) { removeEntityMesh(eng, e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *mc = eng.world().getComponent<ECS::MeshComponent>(e);
                        if (!mc) return Json();
                        Json j;
                        j["source_kind"] = mc->source_kind.empty() ? "box" : mc->source_kind;
                        j["source_path"] = mc->source_path;
                        j["size"] = mc->procedural_size;
                        j["detail"] = mc->procedural_detail;
                        if (const auto *sk = eng.world().getComponent<ECS::SkeletonComponent>(e))
                            if (sk->initialized && sk->model == mc->model) j["skeleton"] = Scene::skeletonSettings(*sk);
                        j["cast_shadow"] = mc->cast_shadow;
                        j["receive_shadow"] = mc->receive_shadow;
                        j["wireframe"] = mc->wireframe;
                        if (!mc->material_overrides.empty() && mc->material_overrides[0] >= 0)
                        {
                            if (const auto *mat = eng.render().scene().material(mc->material_overrides[0]))
                                j["material"] = serializeMaterialSnapshot(*mat);
                        }
                        return j;
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null() || j.empty()) return;
                        const std::string kind = j.value("source_kind", std::string("box"));
                        if (kind == "model" && !j.value("source_path", std::string()).empty())
                            setEntityModelMesh(eng, e, j["source_path"].get<std::string>(), false);
                        else
                            setEntityPrimitiveMesh(eng, e, kind, j.value("size", 1.0f), j.value("detail", 32));

                        if (j.contains("skeleton"))
                            if (auto *sk = eng.world().getComponent<ECS::SkeletonComponent>(e))
                                Scene::applySkeletonSettings(*sk, j["skeleton"]);
                        if (auto *mc = eng.world().getComponent<ECS::MeshComponent>(e))
                        {
                            mc->cast_shadow = j.value("cast_shadow", true);
                            mc->receive_shadow = j.value("receive_shadow", true);
                            mc->wireframe = j.value("wireframe", false);
                        }
                        if (j.contains("material") && j["material"].is_object())
                        {
                            const std::string mname = j["material"].value("name", std::string());
                            Render::MaterialPtr mat = !mname.empty() ? eng.render().scene().findMaterial(mname) : nullptr;
                            if (!mat) mat = makeEntityMaterialUnique(eng, e, mname);
                            if (mat)
                            {
                                applyMaterialSnapshot(*mat, j["material"]);
                                const int32_t idx = eng.render().scene().addMaterial(mat);
                                assignEntityMaterial(eng, e, idx);
                            }
                        }
                    }
                });

                // 2. LightComponent
                list.push_back({
                    "light", "Light3D", "Lighting",
                    "Directional, Omni (Point) or Spot light source with color, intensity, range and shadows.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::LightComponent>(e); },
                    [](Engine &eng, ECS::Entity e) {
                        ECS::LightComponent l;
                        l.type = ECS::LightType::Point;
                        l.intensity = 6.0f;
                        l.range = 14.0f;
                        l.color = Math::Color(1.0f, 0.94f, 0.86f, 1.0f);
                        eng.world().addComponent<ECS::LightComponent>(e, l);
                    },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::LightComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *l = eng.world().getComponent<ECS::LightComponent>(e);
                        if (!l) return Json();
                        return Json{{"type", (int)l->type}, {"color", jColor(l->color)}, {"intensity", l->intensity},
                                    {"range", l->range}, {"inner", l->spot_inner_degrees}, {"outer", l->spot_outer_degrees},
                                    {"shadow", l->cast_shadow}, {"active", l->active}};
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null()) return;
                        ECS::LightComponent l;
                        l.type = (ECS::LightType)j.value("type", 1);
                        l.color = toColor(j.value("color", Json::array()), l.color);
                        l.intensity = j.value("intensity", l.intensity);
                        l.range = j.value("range", l.range);
                        l.spot_inner_degrees = j.value("inner", l.spot_inner_degrees);
                        l.spot_outer_degrees = j.value("outer", l.spot_outer_degrees);
                        l.cast_shadow = j.value("shadow", l.cast_shadow);
                        l.active = j.value("active", true);
                        eng.world().addComponent<ECS::LightComponent>(e, l);
                    }
                });

                // 3. CameraComponent
                list.push_back({
                    "camera", "Camera3D", "Camera",
                    "3D perspective/orthographic game camera (used by Game preview and runtime .gpkg).",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::CameraComponent>(e); },
                    [](Engine &eng, ECS::Entity e) {
                        ECS::CameraComponent cam;
                        cam.active = false;
                        eng.world().addComponent<ECS::CameraComponent>(e, cam);
                    },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::CameraComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *c = eng.world().getComponent<ECS::CameraComponent>(e);
                        if (!c) return Json();
                        return Json{{"fov", c->fov_degrees}, {"near", c->near_plane}, {"far", c->far_plane},
                                    {"ortho", c->orthographic}, {"ortho_size", c->ortho_size},
                                    {"active", c->active}, {"clear_color", jColor(c->clear_color)},
                                    {"exposure", c->exposure}};
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null()) return;
                        ECS::CameraComponent c;
                        c.fov_degrees = j.value("fov", 60.0f);
                        c.near_plane = j.value("near", 0.05f);
                        c.far_plane = j.value("far", 500.0f);
                        c.orthographic = j.value("ortho", false);
                        c.ortho_size = j.value("ortho_size", 10.0f);
                        c.active = j.value("active", false);
                        c.clear_color = toColor(j.value("clear_color", Json::array()), c.clear_color);
                        c.exposure = j.value("exposure", 1.0f);
                        eng.world().addComponent<ECS::CameraComponent>(e, c);
                    }
                });

                // 4. CameraControllerComponent
                list.push_back({
                    "camera_controller", "CameraController", "Camera",
                    "Runtime Orbit / Fly camera controller exported to packaged scenes.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::CameraControllerComponent>(e); },
                    [](Engine &eng, ECS::Entity e) {
                        ECS::CameraControllerComponent ctrl;
                        ctrl.mode = ECS::CameraControllerComponent::Mode::Orbit;
                        ctrl.orbit_target = Math::Vec3(0.0f, 1.2f, 0.0f);
                        ctrl.orbit_distance = 9.0f;
                        ctrl.orbit_yaw_degrees = 22.0f;
                        ctrl.orbit_pitch_degrees = 18.0f;
                        eng.world().addComponent<ECS::CameraControllerComponent>(e, ctrl);
                    },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::CameraControllerComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *c = eng.world().getComponent<ECS::CameraControllerComponent>(e);
                        if (!c) return Json();
                        return Json{{"mode", (int)c->mode}, {"target", jVec3(c->orbit_target)},
                                    {"distance", c->orbit_distance}, {"yaw", c->orbit_yaw_degrees},
                                    {"pitch", c->orbit_pitch_degrees}, {"speed", c->move_speed}};
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null()) return;
                        ECS::CameraControllerComponent c;
                        c.mode = (ECS::CameraControllerComponent::Mode)j.value("mode", 0);
                        c.orbit_target = toVec3(j.value("target", Json::array()), c.orbit_target);
                        c.orbit_distance = j.value("distance", 9.0f);
                        c.orbit_yaw_degrees = j.value("yaw", 22.0f);
                        c.orbit_pitch_degrees = j.value("pitch", 18.0f);
                        c.move_speed = j.value("speed", 4.0f);
                        eng.world().addComponent<ECS::CameraControllerComponent>(e, c);
                    }
                });

                // 5. ParticleEmitterComponent
                list.push_back({
                    "particles", "ParticleEmitter3D", "VFX",
                    "Full 3D particle emitter with presets, color gradient, size curve, bursts & physics collisions.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::ParticleEmitterComponent>(e); },
                    [](Engine &eng, ECS::Entity e) {
                        ECS::ParticleEmitterComponent pe;
                        Particles::applyPreset(pe, Particles::ParticlePreset::Magic);
                        pe.texture = "builtin:soft";
                        eng.world().addComponent<ECS::ParticleEmitterComponent>(e, pe);
                    },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::ParticleEmitterComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *pe = eng.world().getComponent<ECS::ParticleEmitterComponent>(e);
                        if (!pe) return Json();
                        try { return Json::parse(Particles::saveEmitterConfig(*pe, 0)); }
                        catch (...) { return Json(); }
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null()) return;
                        ECS::ParticleEmitterComponent pe;
                        Particles::loadEmitterConfig(j.dump(), pe);
                        pe.initialized = false;
                        pe.prewarm_remaining = pe.prewarm;
                        eng.world().addComponent<ECS::ParticleEmitterComponent>(e, pe);
                    }
                });

                // 5b. TrailRendererComponent
                list.push_back({
                    "trail_renderer", "TrailRenderer3D", "VFX",
                    "World-space 3D ribbon trail with width curve, color gradient and alignment modes.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::TrailRendererComponent>(e); },
                    [](Engine &eng, ECS::Entity e) {
                        ECS::TrailRendererComponent tr;
                        Particles::applyTrailPreset(tr, Particles::TrailPreset::EnergyRibbon);
                        eng.world().addComponent<ECS::TrailRendererComponent>(e, std::move(tr));
                    },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::TrailRendererComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *tr = eng.world().getComponent<ECS::TrailRendererComponent>(e);
                        if (!tr) return Json();
                        try { return Json::parse(Particles::saveTrailConfig(*tr, 0)); }
                        catch (...) { return Json(); }
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null()) return;
                        ECS::TrailRendererComponent tr;
                        Particles::loadTrailConfig(j.dump(), tr);
                        tr.initialized = false;
                        eng.world().addComponent<ECS::TrailRendererComponent>(e, std::move(tr));
                    }
                });

                // 5c-0. AnimationPlayerComponent (standalone keyframe & clip player; also auto-attached for animated .glb models)
                list.push_back({
                    "animation_player", "AnimationPlayer", "Animation",
                    "Keyframe clip player supporting imported skeletal clips and standalone .anim.json node animations.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::AnimationPlayerComponent>(e); },
                    [](Engine &eng, ECS::Entity e) {
                        if (eng.hasAnimation() && eng.animation().setupModel(eng.world(), e)) return;
                        auto &ap = eng.world().addComponent<ECS::AnimationPlayerComponent>(e);
                        ap.library = std::make_shared<Animation::AnimationLibrary>();
                        // Seed a non-destructive 2s transform hover clip for standalone non-skeletal 3D nodes.
                        Math::Vec3 base_pos(0.0f);
                        if (const auto *tc = eng.world().getComponent<ECS::TransformComponent>(e))
                            base_pos = tc->position;
                        auto clip = std::make_shared<Animation::AnimationClip>();
                        clip->name = "Hover";
                        clip->duration = 2.0f;
                        clip->loop_mode = Animation::LoopMode::Repeat;
                        Animation::AnimationTrack tr;
                        tr.node_index = -1;
                        tr.channel = Animation::Channel::Position;
                        tr.interpolation = Animation::Interpolation::Linear;
                        tr.addKey({0.0f, base_pos});
                        tr.addKey({1.0f, base_pos + Math::Vec3(0.0f, 0.35f, 0.0f)});
                        tr.addKey({2.0f, base_pos});
                        clip->tracks.push_back(std::move(tr));
                        ap.library->add(clip);
                        ap.player.setLibrary(ap.library.get());
                        ap.initial_clip = "Hover";
                        ap.auto_play = true;
                        ap.player.play("Hover");
                        ap.initialized = true;
                        if (auto *at = eng.world().getComponent<ECS::AnimationTreeComponent>(e))
                            at->tree.setLibrary(ap.library.get());
                    },
                    [](Engine &eng, ECS::Entity e) {
                        if (auto *at = eng.world().getComponent<ECS::AnimationTreeComponent>(e))
                            at->tree.setLibrary(nullptr);
                        eng.world().removeComponent<ECS::AnimationPlayerComponent>(e);
                    },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *ap = eng.world().getComponent<ECS::AnimationPlayerComponent>(e);
                        if (!ap) return Json();
                        return Json{
                            {"enabled", ap->enabled},
                            {"auto_play", ap->auto_play},
                            {"initial_clip", ap->initial_clip},
                            {"speed", ap->player.speed()},
                            {"apply_root_motion", ap->apply_root_motion},
                            {"clips", ap->clip_assets}
                        };
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null() || !j.is_object()) return;
                        if (eng.hasAnimation() && !eng.world().hasComponent<ECS::AnimationPlayerComponent>(e))
                            eng.animation().setupModel(eng.world(), e);
                        auto *existing = eng.world().getComponent<ECS::AnimationPlayerComponent>(e);
                        auto &ap = existing ? *existing : eng.world().addComponent<ECS::AnimationPlayerComponent>(e);
                        if (!ap.library) ap.library = std::make_shared<Animation::AnimationLibrary>();
                        ap.enabled = j.value("enabled", ap.enabled);
                        ap.auto_play = j.value("auto_play", ap.auto_play);
                        ap.apply_root_motion = j.value("apply_root_motion", ap.apply_root_motion);
                        ap.player.setSpeed(j.value("speed", ap.player.speed()));
                        const std::string root = !eng.packageRoot().empty() ? eng.packageRoot() : eng.config().asset_dir;
                        if (j.contains("clips") && j["clips"].is_array())
                        {
                            ap.clip_assets.clear();
                            for (const auto &cj : j["clips"])
                            {
                                if (!cj.is_string() || cj.get<std::string>().empty()) continue;
                                const std::string p = cj.get<std::string>();
                                ap.clip_assets.push_back(p);
                                std::shared_ptr<Animation::AnimationClip> clip;
                                if (Animation::loadClipFromResource(p, root, clip) && clip)
                                {
                                    ap.library->remove(clip->name);
                                    ap.library->add(clip);
                                }
                            }
                        }
                        ap.player.setLibrary(ap.library.get());
                        const std::string ic = j.value("initial_clip", ap.initial_clip);
                        if (!ic.empty()) ap.initial_clip = ic;
                        if (ap.auto_play && !ap.initial_clip.empty() && ap.library->contains(ap.initial_clip))
                            ap.player.play(ap.initial_clip);
                        ap.initialized = true;
                        if (auto *at = eng.world().getComponent<ECS::AnimationTreeComponent>(e))
                            at->tree.setLibrary(ap.library.get());
                    }
                });

                // 5c. AnimationTreeComponent
                list.push_back({
                    "animation_tree", "AnimationTree", "Animation",
                    "Visual animation state machine, BlendSpace 1D/2D, layered bone masks and clip events.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::AnimationTreeComponent>(e); },
                    [](Engine &eng, ECS::Entity e) {
                        if (eng.hasAnimation() && !eng.world().hasComponent<ECS::AnimationPlayerComponent>(e))
                            eng.animation().setupModel(eng.world(), e);
                        ECS::AnimationTreeComponent at;
                        auto sm = std::make_shared<Animation::StateMachineNode>();
                        std::vector<std::string> clips;
                        if (const auto *ap = eng.world().getComponent<ECS::AnimationPlayerComponent>(e); ap && ap->library)
                            clips = ap->library->names();
                        if (clips.empty()) clips = {"Idle", "Walk", "Run"};
                        for (size_t i = 0; i < clips.size() && i < 4; ++i)
                        {
                            Animation::AnimationState st;
                            st.name = clips[i];
                            st.clip = clips[i];
                            st.speed = 1.0f;
                            st.editor_pos = Math::Vec2(60.0f + (float)i * 210.0f, 80.0f);
                            st.has_editor_pos = true;
                            sm->machine.states.push_back(std::move(st));
                        }
                        if (sm->machine.states.size() >= 2)
                        {
                            sm->machine.transitions.push_back({sm->machine.states[0].name, sm->machine.states[1].name,
                                Animation::TransitionMode::Immediate, Animation::AdvanceMode::Auto, 0.25f, 1, true, "speed >= 0.2"});
                            sm->machine.transitions.push_back({sm->machine.states[1].name, sm->machine.states[0].name,
                                Animation::TransitionMode::Immediate, Animation::AdvanceMode::Auto, 0.25f, 1, true, "speed < 0.2"});
                            at.tree.setParameter("speed", 0.0f);
                        }
                        at.tree.initial_state = sm->machine.states.empty() ? std::string() : sm->machine.states.front().name;
                        at.tree.root = sm;
                        at.tree.active = true;
                        at.enabled = true;
                        auto &added = eng.world().addComponent<ECS::AnimationTreeComponent>(e, std::move(at));
                        if (const auto *ap = eng.world().getComponent<ECS::AnimationPlayerComponent>(e); ap && ap->library)
                        {
                            added.tree.setLibrary(ap->library.get());
                            if (!added.tree.initial_state.empty())
                                if (auto *m = Animation::findStateMachine(added.tree.root))
                                    m->start(added.tree.initial_state, *ap->library);
                        }
                    },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::AnimationTreeComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *at = eng.world().getComponent<ECS::AnimationTreeComponent>(e);
                        if (!at) return Json();
                        try
                        {
                            Json j = Json::parse(Animation::treeToJson(at->tree, 0));
                            j["enabled"] = at->enabled;
                            j["graph"] = at->tree.graph_asset;
                            return j;
                        }
                        catch (...) { return Json(); }
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null() || !j.is_object()) return;
                        ECS::AnimationTreeComponent at;
                        at.enabled = j.value("enabled", true);
                        const std::string g = j.value("graph", std::string());
                        if (!g.empty())
                        {
                            const std::string root = !eng.packageRoot().empty() ? eng.packageRoot() : eng.config().asset_dir;
                            Animation::loadTreeFromResource(g, root, at.tree);
                            at.tree.graph_asset = g;
                        }
                        if (j.contains("root") && j["root"].is_object())
                        {
                            Json norm = j;
                            if (!norm.contains("version")) norm["version"] = 1;
                            if (!norm.contains("kind")) norm["kind"] = "Genesis.AnimationTree";
                            Animation::treeFromJson(norm.dump(), at.tree);
                        }
                        if (j.contains("active") && j["active"].is_boolean())
                            at.tree.active = j["active"].get<bool>();
                        if (j.contains("initial_state") && j["initial_state"].is_string())
                            at.tree.initial_state = j["initial_state"].get<std::string>();
                        auto &added = eng.world().addComponent<ECS::AnimationTreeComponent>(e, std::move(at));
                        if (auto *ap = eng.world().getComponent<ECS::AnimationPlayerComponent>(e); ap && ap->library)
                        {
                            added.tree.setLibrary(ap->library.get());
                            ap->synced_clip_events_revision = 0;
                            if (auto *m = Animation::findStateMachine(added.tree.root))
                            {
                                if (!added.tree.initial_state.empty()) m->start(added.tree.initial_state, *ap->library);
                                else if (!m->states.empty()) m->start(m->states.front().name, *ap->library);
                            }
                        }
                    }
                });

                // 5d. NavMeshVolumeComponent
                list.push_back({
                    "nav_mesh", "NavMeshVolume", "AI & Navigation",
                    "2.5D navigation mesh bake volume with automatic obstacle erosion and debug visualization.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::NavMeshVolumeComponent>(e); },
                    [](Engine &eng, ECS::Entity e) {
                        ECS::NavMeshVolumeComponent nm;
                        eng.world().addComponent<ECS::NavMeshVolumeComponent>(e, std::move(nm));
                    },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::NavMeshVolumeComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *nm = eng.world().getComponent<ECS::NavMeshVolumeComponent>(e);
                        return nm ? Json(*nm) : Json();
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null() || !j.is_object()) return;
                        eng.world().addComponent<ECS::NavMeshVolumeComponent>(e, j.get<ECS::NavMeshVolumeComponent>());
                    }
                });

                // 5e. NavObstacleComponent
                list.push_back({
                    "nav_obstacle", "NavObstacle", "AI & Navigation",
                    "Dynamic NavMesh obstacle carver or traversal area-cost penalty zone.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::NavObstacleComponent>(e); },
                    [](Engine &eng, ECS::Entity e) {
                        eng.world().addComponent<ECS::NavObstacleComponent>(e, ECS::NavObstacleComponent{});
                    },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::NavObstacleComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *no = eng.world().getComponent<ECS::NavObstacleComponent>(e);
                        return no ? Json(*no) : Json();
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null() || !j.is_object()) return;
                        eng.world().addComponent<ECS::NavObstacleComponent>(e, j.get<ECS::NavObstacleComponent>());
                    }
                });

                // 5f. NavAgentComponent
                list.push_back({
                    "nav_agent", "NavAgent", "AI & Navigation",
                    "A* pathfinding agent with local crowd avoidance and AnimationTree speed sync.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::NavAgentComponent>(e); },
                    [](Engine &eng, ECS::Entity e) {
                        eng.world().addComponent<ECS::NavAgentComponent>(e, ECS::NavAgentComponent{});
                    },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::NavAgentComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *na = eng.world().getComponent<ECS::NavAgentComponent>(e);
                        return na ? Json(*na) : Json();
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null() || !j.is_object()) return;
                        eng.world().addComponent<ECS::NavAgentComponent>(e, j.get<ECS::NavAgentComponent>());
                    }
                });

                // 5g. BehaviorTreeComponent
                list.push_back({
                    "behavior_tree", "BehaviorTree", "AI & Navigation",
                    "Hierarchical AI behavior tree with typed blackboard, patrol/chase/animation actions and .bt.json persistence.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::BehaviorTreeComponent>(e); },
                    [](Engine &eng, ECS::Entity e) {
                        ECS::BehaviorTreeComponent bt;
                        auto root = std::make_shared<Navigation::BTNode>();
                        root->type = Navigation::BTNodeType::Sequence;
                        root->name = "Root Sequence";
                        auto wait = std::make_shared<Navigation::BTNode>();
                        wait->type = Navigation::BTNodeType::Wait;
                        wait->name = "Wait 1s";
                        wait->duration = 1.0f;
                        root->children.push_back(wait);
                        bt.tree.root = root;
                        bt.tree.assignMissingIds();
                        eng.world().addComponent<ECS::BehaviorTreeComponent>(e, std::move(bt));
                    },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::BehaviorTreeComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *bt = eng.world().getComponent<ECS::BehaviorTreeComponent>(e);
                        if (!bt) return Json();
                        try
                        {
                            Json j = Json::parse(Navigation::btToJson(bt->tree, 0));
                            j["enabled"] = bt->enabled;
                            j["active"] = bt->active;
                            j["tick_interval"] = bt->tick_interval;
                            j["tree"] = bt->tree_asset;
                            return j;
                        }
                        catch (...) { return Json(); }
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null() || !j.is_object()) return;
                        ECS::BehaviorTreeComponent bt;
                        bt.enabled = j.value("enabled", true);
                        bt.active = j.value("active", true);
                        bt.tick_interval = std::max(0.0f, j.value("tick_interval", 0.0f));
                        const std::string t = j.value("tree", std::string());
                        if (!t.empty())
                        {
                            const std::string root = !eng.packageRoot().empty() ? eng.packageRoot() : eng.config().asset_dir;
                            Navigation::loadBehaviorTreeFromResource(t, root, bt.tree);
                            bt.tree_asset = t;
                        }
                        if (j.contains("root") && j["root"].is_object())
                        {
                            Json norm = j;
                            if (!norm.contains("version")) norm["version"] = 1;
                            if (!norm.contains("kind")) norm["kind"] = "Genesis.BehaviorTree";
                            Navigation::btFromJson(norm.dump(), bt.tree);
                        }
                        eng.world().addComponent<ECS::BehaviorTreeComponent>(e, std::move(bt));
                    }
                });

                // 6. EnvironmentComponent
                list.push_back({
                    "environment", "WorldEnvironment", "Rendering",
                    "HDR equirectangular skybox and image-based lighting (IBL) environment.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::EnvironmentComponent>(e); },
                    [](Engine &eng, ECS::Entity e) {
                        ECS::EnvironmentComponent env;
                        const std::string hdr = ResourceIO::joinPath(eng.config().asset_dir, "textures/sky_equirect.hdr");
                        if (ResourceIO::fileExists(hdr)) env.hdr_equirect_path = hdr;
                        env.ibl_dirty = true;
                        eng.world().addComponent<ECS::EnvironmentComponent>(e, env);
                    },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::EnvironmentComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *env = eng.world().getComponent<ECS::EnvironmentComponent>(e);
                        if (!env) return Json();
                        return Json{{"hdr", env->hdr_equirect_path}, {"intensity", env->env_intensity},
                                    {"rotation", env->env_rotation_degrees}, {"skybox", env->show_skybox},
                                    {"ibl", env->use_ibl}};
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null()) return;
                        ECS::EnvironmentComponent env;
                        env.hdr_equirect_path = j.value("hdr", std::string());
                        env.env_intensity = j.value("intensity", 1.0f);
                        env.env_rotation_degrees = j.value("rotation", 0.0f);
                        env.show_skybox = j.value("skybox", true);
                        env.use_ibl = j.value("ibl", true);
                        env.ibl_dirty = true;
                        eng.world().addComponent<ECS::EnvironmentComponent>(e, env);
                    }
                });

                // 7. RigidBodyComponent
                list.push_back({
                    "rigidbody", "RigidBody3D", "Physics",
                    "Static, Dynamic or Kinematic physics body (mass, restitution, friction, gravity).",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::RigidBodyComponent>(e); },
                    [](Engine &eng, ECS::Entity e) {
                        ECS::RigidBodyComponent rb;
                        rb.type = ECS::BodyType::Static;
                        eng.world().addComponent<ECS::RigidBodyComponent>(e, rb);
                    },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::RigidBodyComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *rb = eng.world().getComponent<ECS::RigidBodyComponent>(e);
                        if (!rb) return Json();
                        return Json{{"type", (int)rb->type}, {"mass", rb->mass}, {"restitution", rb->restitution},
                                    {"friction", rb->friction}, {"linear_damping", rb->linear_damping},
                                    {"angular_damping", rb->angular_damping}, {"gravity_scale", rb->gravity_scale},
                                    {"use_gravity", rb->use_gravity}, {"allow_sleep", rb->allow_sleep}};
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null()) return;
                        ECS::RigidBodyComponent rb;
                        rb.type = (ECS::BodyType)j.value("type", 0);
                        rb.mass = j.value("mass", 1.0f);
                        rb.restitution = j.value("restitution", 0.3f);
                        rb.friction = j.value("friction", 0.55f);
                        rb.linear_damping = j.value("linear_damping", 0.04f);
                        rb.angular_damping = j.value("angular_damping", 0.08f);
                        rb.gravity_scale = j.value("gravity_scale", 1.0f);
                        rb.use_gravity = j.value("use_gravity", true);
                        rb.allow_sleep = j.value("allow_sleep", true);
                        eng.world().addComponent<ECS::RigidBodyComponent>(e, rb);
                    }
                });

                // 8. ColliderComponent
                list.push_back({
                    "collider", "Collider3D", "Physics",
                    "Collision shape (Box, Sphere, Plane, Capsule) interacting with rigid bodies and particles.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::ColliderComponent>(e); },
                    [](Engine &eng, ECS::Entity e) {
                        ECS::ColliderComponent col;
                        col.shape = ECS::ColliderShape::Box;
                        if (const auto *mc = eng.world().getComponent<ECS::MeshComponent>(e))
                        {
                            if (mc->source_kind == "plane") col.shape = ECS::ColliderShape::Plane;
                            else if (mc->source_kind == "sphere") { col.shape = ECS::ColliderShape::Sphere; col.radius = mc->procedural_size * 0.5f; }
                            else if (mc->source_kind == "capsule") { col.shape = ECS::ColliderShape::Capsule; col.radius = mc->procedural_size * 0.3f; col.height = mc->procedural_size; }
                        }
                        eng.world().addComponent<ECS::ColliderComponent>(e, col);
                    },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::ColliderComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *c = eng.world().getComponent<ECS::ColliderComponent>(e);
                        if (!c) return Json();
                        return Json{{"shape", (int)c->shape}, {"half_extents", jVec3(c->half_extents)},
                                    {"radius", c->radius}, {"height", c->height}, {"center", jVec3(c->center)},
                                    {"is_trigger", c->is_trigger}, {"debug_draw", c->debug_draw}};
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null()) return;
                        ECS::ColliderComponent c;
                        c.shape = (ECS::ColliderShape)j.value("shape", 1);
                        c.half_extents = toVec3(j.value("half_extents", Json::array()), c.half_extents);
                        c.radius = j.value("radius", 0.5f);
                        c.height = j.value("height", 1.0f);
                        c.center = toVec3(j.value("center", Json::array()), c.center);
                        c.is_trigger = j.value("is_trigger", false);
                        c.debug_draw = j.value("debug_draw", true);
                        eng.world().addComponent<ECS::ColliderComponent>(e, c);
                    }
                });

                // 9. HingeJointComponent
                list.push_back({
                    "hinge", "HingeJoint3D", "Physics",
                    "Revolute hinge constraint with optional angular limits and motor.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::HingeJointComponent>(e); },
                    [](Engine &eng, ECS::Entity e) { eng.world().addComponent<ECS::HingeJointComponent>(e); },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::HingeJointComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *h = eng.world().getComponent<ECS::HingeJointComponent>(e);
                        if (!h) return Json();
                        return Json{{"other", (int64_t)h->other}, {"anchor", jVec3(h->anchor)}, {"axis", jVec3(h->axis)},
                                    {"enable_limit", h->enable_limit}, {"min_angle", h->min_angle_degrees},
                                    {"max_angle", h->max_angle_degrees}, {"enable_motor", h->enable_motor},
                                    {"motor_speed", h->motor_speed}, {"motor_force", h->motor_force}};
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null()) return;
                        ECS::HingeJointComponent h;
                        h.other = (ECS::EntityId)j.value("other", (int64_t)ECS::kInvalidEntityId);
                        h.anchor = toVec3(j.value("anchor", Json::array()), h.anchor);
                        h.axis = toVec3(j.value("axis", Json::array()), h.axis);
                        h.enable_limit = j.value("enable_limit", false);
                        h.min_angle_degrees = j.value("min_angle", -180.0f);
                        h.max_angle_degrees = j.value("max_angle", 180.0f);
                        h.enable_motor = j.value("enable_motor", false);
                        h.motor_speed = j.value("motor_speed", 0.0f);
                        h.motor_force = j.value("motor_force", 0.0f);
                        eng.world().addComponent<ECS::HingeJointComponent>(e, h);
                    }
                });

                // 10. TextComponent (Label3D / HUD Text)
                list.push_back({
                    "text", "Label3D / Text", "Rendering",
                    "Signed-distance-field 3D world label or 2D screen-space text.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::TextComponent>(e); },
                    [](Engine &eng, ECS::Entity e) {
                        ECS::TextComponent t;
                        t.text = "Label3D";
                        t.size = 0.22f;
                        t.outline = 0.16f;
                        t.outline_color = Math::Color(0.0f, 0.0f, 0.0f, 0.85f);
                        eng.world().addComponent<ECS::TextComponent>(e, t);
                    },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::TextComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *t = eng.world().getComponent<ECS::TextComponent>(e);
                        if (!t) return Json();
                        return Json{{"text", t->text}, {"size", t->size}, {"color", jColor(t->color)},
                                    {"outline", t->outline}, {"outline_color", jColor(t->outline_color)},
                                    {"offset", jVec3(t->offset)}, {"align", t->align}, {"billboard", t->billboard},
                                    {"screen_space", t->screen_space}, {"depth_test", t->depth_test}};
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null()) return;
                        ECS::TextComponent t;
                        t.text = j.value("text", std::string("Label"));
                        t.size = j.value("size", 0.22f);
                        t.color = toColor(j.value("color", Json::array()), t.color);
                        t.outline = j.value("outline", 0.0f);
                        t.outline_color = toColor(j.value("outline_color", Json::array()), t.outline_color);
                        t.offset = toVec3(j.value("offset", Json::array()), t.offset);
                        t.align = j.value("align", 1u);
                        t.billboard = j.value("billboard", true);
                        t.screen_space = j.value("screen_space", false);
                        t.depth_test = j.value("depth_test", true);
                        eng.world().addComponent<ECS::TextComponent>(e, t);
                    }
                });

                // 11. SpriteAnimationComponent
                list.push_back({
                    "sprite", "Sprite / Sequence Animation", "2D & UI",
                    "2D screen-space or 3D billboard sprite / sprite-sheet sequence.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::SpriteAnimationComponent>(e); },
                    [](Engine &eng, ECS::Entity e) {
                        ECS::SpriteAnimationComponent sp;
                        sp.texture = "builtin:soft";
                        sp.columns = 1;
                        sp.rows = 1;
                        sp.frame_count = 1;
                        const auto *meta = metaOf(eng.world(), e);
                        sp.screen_space = meta && isNodeKind2D(meta->kind);
                        if (!sp.screen_space) sp.size = 1.2f;
                        sp.tree_visible = isVisibleInTree(eng.world(), e);
                        eng.world().addComponent<ECS::SpriteAnimationComponent>(e, sp);
                    },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::SpriteAnimationComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        return captureSpriteComponent(eng, e);
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        restoreSpriteComponent(eng, e, j);
                    }
                });

                // 11c. VideoComponent
                list.push_back({
                    "video", "Video Player", "2D & UI",
                    "In-process video playback (MP4/MOV/MKV/WebM) with speed, loop and screen/world placement.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::VideoComponent>(e); },
                    [](Engine &eng, ECS::Entity e) {
                        ECS::VideoComponent v;
                        v.size = 320.0f;
                        v.screen_space = true;
                        v.tree_visible = isVisibleInTree(eng.world(), e);
                        eng.world().addComponent<ECS::VideoComponent>(e, v);
                    },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::VideoComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *v = eng.world().getComponent<ECS::VideoComponent>(e);
                        if (!v) return Json();
                        return Json{{"path", v->path}, {"poster", v->poster},
                                    {"autoplay", v->autoplay}, {"playing", v->playing},
                                    {"loop", v->loop}, {"speed", v->speed},
                                    {"audio_enabled", v->audio_enabled}, {"volume", v->volume}, {"bus", v->bus},
                                    {"max_dimension", v->max_dimension},
                                    {"frame_id", v->frame_id != v->last_frame_id ? v->frame_id : v->initial_frame},
                                    {"screen_space", v->screen_space}, {"size", v->size},
                                    {"rotation_degrees", v->rotation_degrees}, {"z_index", v->z_index},
                                    {"keep_aspect", v->keep_aspect},
                                    {"screen_position", jVec3(v->screen_position)}, {"tint", jColor(v->tint)},
                                    {"depth_test", v->depth_test}, {"billboard", v->billboard}, {"visible", v->visible},
                                    {"flip_h", v->flip_h}, {"flip_v", v->flip_v}};
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null()) return;
                        ECS::VideoComponent v;
                        v.path = j.value("path", j.value("video", j.value("video_path", j.value("source", std::string()))));
                        v.poster = j.value("poster", std::string());
                        v.autoplay = j.value("autoplay", true);
                        v.playing = j.value("playing", v.autoplay);
                        v.loop = j.value("loop", j.value("play_mode", std::string()) == "loop");
                        v.speed = std::max(0.f, j.value("speed", 1.0f));
                        v.audio_enabled = j.value("audio_enabled", j.value("play_audio", false));
                        v.volume = std::clamp(j.value("volume", 1.f), 0.f, 1.f);
                        v.bus = j.value("bus", v.bus);
                        v.max_dimension = static_cast<uint32_t>(std::clamp<int64_t>(
                            j.value("max_dimension", int64_t(0)), 0, UINT32_MAX));
                        v.initial_frame = mediaInitialFrame(j);
                        v.frame_id = v.last_frame_id = v.initial_frame;
                        v.screen_space = j.value("screen_space", v.screen_space);
                        v.size = j.value("size", 320.0f);
                        v.rotation_degrees = j.value("rotation_degrees", 0.f);
                        v.z_index = j.value("z_index", 0);
                        v.keep_aspect = j.value("keep_aspect", true);
                        v.depth_test = j.value("depth_test", false);
                        v.billboard = j.value("billboard", true);
                        v.screen_position = toVec3(j.value("screen_position", Json::array()), v.screen_position);
                        v.tint = toColor(j.value("tint", Json::array()), v.tint);
                        v.visible = j.value("visible", true);
                        v.flip_h = j.value("flip_h", false);
                        v.flip_v = j.value("flip_v", false);
                        v.tree_visible = isVisibleInTree(eng.world(), e);
                        eng.world().addComponent<ECS::VideoComponent>(e, v);
                    }
                });

                // 12. ScriptComponent (Lua / JavaScript)
                list.push_back({
                    "script", "Script (Lua / JS)", "Scripting",
                    "Attaches a Lua (.lua) or V8 JavaScript (.js) behaviour script to this entity.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::ScriptComponent>(e); },
                    [](Engine &eng, ECS::Entity e) {
                        ECS::ScriptComponent sc;
                        sc.language = ECS::ScriptLanguage::Lua;
                        sc.asset_root = eng.config().asset_dir;
                        eng.world().addComponent<ECS::ScriptComponent>(e, sc);
                    },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::ScriptComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *s = eng.world().getComponent<ECS::ScriptComponent>(e);
                        if (!s) return Json();
                        return Json{{"path", s->script_path}, {"code", s->inline_code},
                                    {"language", (int)s->language}, {"enabled", s->enabled}};
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null()) return;
                        ECS::ScriptComponent s;
                        s.script_path = j.value("path", std::string());
                        s.inline_code = j.value("code", std::string());
                        s.language = (ECS::ScriptLanguage)j.value("language", 0);
                        s.enabled = j.value("enabled", true);
                        s.asset_root = eng.config().asset_dir;
                        eng.world().addComponent<ECS::ScriptComponent>(e, s);
                    }
                });

                // 13. AudioStreamPlayer3DComponent
                list.push_back({
                    "audio_player_3d", "AudioStreamPlayer3D", "Audio",
                    "3D spatial sound emitter with distance attenuation, Doppler & bus routing.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::AudioStreamPlayer3DComponent>(e); },
                    [](Engine &eng, ECS::Entity e) { eng.world().addComponent<ECS::AudioStreamPlayer3DComponent>(e); },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::AudioStreamPlayer3DComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *a = eng.world().getComponent<ECS::AudioStreamPlayer3DComponent>(e);
                        if (!a) return Json();
                        return Json{{"stream", a->stream_path}, {"bus", a->bus}, {"volume_db", a->volume_db},
                                    {"pitch_scale", a->pitch_scale},
                                    {"attenuation_model", static_cast<int>(a->attenuation_model)},
                                    {"unit_size", a->unit_size}, {"max_db", a->max_db},
                                    {"max_distance", a->max_distance}, {"panning_strength", a->panning_strength},
                                    {"emission_angle_enabled", a->emission_angle_enabled},
                                    {"emission_angle_degrees", a->emission_angle_degrees},
                                    {"doppler_tracking", static_cast<int>(a->doppler_tracking)},
                                    {"doppler_scale", a->doppler_scale},
                                    {"occlusion_enabled", a->occlusion_enabled},
                                    {"occlusion_damp_db", a->occlusion_damp_db},
                                    {"occlusion_cutoff_hz", a->occlusion_cutoff_hz},
                                    {"occlusion_smoothing", a->occlusion_smoothing},
                                    {"reverb_send_scale", a->reverb_send_scale},
                                    {"debug_draw", a->debug_draw},
                                    {"autoplay", a->autoplay}, {"loop", a->loop}};
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null()) return;
                        ECS::AudioStreamPlayer3DComponent a;
                        a.stream_path = j.value("stream", std::string());
                        a.bus = j.value("bus", std::string("SFX"));
                        a.volume_db = j.value("volume_db", 0.0f);
                        a.pitch_scale = j.value("pitch_scale", 1.0f);
                        a.attenuation_model = static_cast<Audio::AttenuationModel>(j.value("attenuation_model", 0));
                        a.unit_size = j.value("unit_size", 4.5f);
                        a.max_db = j.value("max_db", a.max_db);
                        a.max_distance = j.value("max_distance", 0.0f);
                        a.panning_strength = j.value("panning_strength", a.panning_strength);
                        a.emission_angle_enabled = j.value("emission_angle_enabled", a.emission_angle_enabled);
                        a.emission_angle_degrees = j.value("emission_angle_degrees", a.emission_angle_degrees);
                        a.doppler_tracking = static_cast<Audio::DopplerTracking>(j.value("doppler_tracking", 1));
                        a.doppler_scale = j.value("doppler_scale", a.doppler_scale);
                        a.occlusion_enabled = j.value("occlusion_enabled", a.occlusion_enabled);
                        a.occlusion_damp_db = j.value("occlusion_damp_db", a.occlusion_damp_db);
                        a.occlusion_cutoff_hz = j.value("occlusion_cutoff_hz", a.occlusion_cutoff_hz);
                        a.occlusion_smoothing = j.value("occlusion_smoothing", a.occlusion_smoothing);
                        a.reverb_send_scale = j.value("reverb_send_scale", a.reverb_send_scale);
                        a.debug_draw = j.value("debug_draw", a.debug_draw);
                        a.autoplay = j.value("autoplay", false);
                        a.loop = j.value("loop", false);
                        eng.world().addComponent<ECS::AudioStreamPlayer3DComponent>(e, a);
                    }
                });

                list.push_back({
                    "multiplayer_sync", "MultiplayerSync", "Multiplayer",
                    "Host sends local position, rotation and integer state to one client. Connect in Game > Multiplayer.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::MultiplayerSyncComponent>(e); },
                    [](Engine &eng, ECS::Entity e) {
                        std::vector<int> ids;
                        eng.world().each<ECS::MultiplayerSyncComponent>([&](ECS::Entity, const auto &s) {
                            ids.push_back(s.network_id);
                        });
                        std::sort(ids.begin(), ids.end());
                        int id = 1;
                        for (int used : ids) if (id == used) ++id;
                        eng.world().addComponent<ECS::MultiplayerSyncComponent>(e).network_id = id;
                    },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::MultiplayerSyncComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *s = eng.world().getComponent<ECS::MultiplayerSyncComponent>(e);
                        if (!s) return Json();
                        return Json{{"network_id", s->network_id}, {"smooth_ms", s->smooth_ms}};
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (!j.is_object()) return;
                        auto &w = eng.world();
                        auto *s = w.getComponent<ECS::MultiplayerSyncComponent>(e);
                        if (!s) s = &w.addComponent<ECS::MultiplayerSyncComponent>(e);
                        s->network_id = j.value("network_id", 1);
                        s->smooth_ms = j.value("smooth_ms", 40.f);
                    }
                });
                // 13b. AudioReverbZoneComponent (P4-4)
                list.push_back({
                    "audio_reverb_zone", "AudioReverbZone", "Audio",
                    "3D spatial reverb zone with Sphere/Box bounds, smooth blend distance & auxiliary send.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::AudioReverbZoneComponent>(e); },
                    [](Engine &eng, ECS::Entity e) { eng.world().addComponent<ECS::AudioReverbZoneComponent>(e); },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::AudioReverbZoneComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *z = eng.world().getComponent<ECS::AudioReverbZoneComponent>(e);
                        if (!z) return Json();
                        return Json{{"enabled", z->enabled}, {"shape", Audio::reverbZoneShapeName(z->shape)},
                                    {"radius", z->radius},
                                    {"half_extents", Json::array({z->half_extents.x, z->half_extents.y, z->half_extents.z})},
                                    {"blend_distance", z->blend_distance}, {"reverb_bus", z->reverb_bus},
                                    {"send_level", z->send_level}, {"override_bus_reverb", z->override_bus_reverb},
                                    {"room_size", z->room_size}, {"damping", z->damping},
                                    {"wet", z->wet}, {"spread", z->spread},
                                    {"priority", z->priority}, {"debug_draw", z->debug_draw}};
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null()) return;
                        ECS::AudioReverbZoneComponent z;
                        z.enabled = j.value("enabled", z.enabled);
                        Audio::parseReverbZoneShape(j.value("shape", std::string("box")), z.shape);
                        z.radius = j.value("radius", z.radius);
                        if (j.contains("half_extents") && j["half_extents"].is_array() && j["half_extents"].size() == 3)
                            z.half_extents = Math::Vec3(j["half_extents"][0], j["half_extents"][1], j["half_extents"][2]);
                        z.blend_distance = j.value("blend_distance", z.blend_distance);
                        z.reverb_bus = j.value("reverb_bus", z.reverb_bus);
                        z.send_level = j.value("send_level", z.send_level);
                        z.override_bus_reverb = j.value("override_bus_reverb", z.override_bus_reverb);
                        z.room_size = j.value("room_size", z.room_size);
                        z.damping = j.value("damping", z.damping);
                        z.wet = j.value("wet", z.wet);
                        z.spread = j.value("spread", z.spread);
                        z.priority = j.value("priority", z.priority);
                        z.debug_draw = j.value("debug_draw", z.debug_draw);
                        eng.world().addComponent<ECS::AudioReverbZoneComponent>(e, z);
                    }
                });
                // 14. AudioStreamPlayer2DComponent
                list.push_back({
                    "audio_player_2d", "AudioStreamPlayer2D", "Audio",
                    "2D positional stereo-panned sound emitter.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::AudioStreamPlayer2DComponent>(e); },
                    [](Engine &eng, ECS::Entity e) { eng.world().addComponent<ECS::AudioStreamPlayer2DComponent>(e); },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::AudioStreamPlayer2DComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *a = eng.world().getComponent<ECS::AudioStreamPlayer2DComponent>(e);
                        if (!a) return Json();
                        return Json{{"stream", a->stream_path}, {"bus", a->bus}, {"volume_db", a->volume_db},
                                    {"pitch_scale", a->pitch_scale}, {"max_distance", a->max_distance},
                                    {"attenuation", a->attenuation}, {"panning_strength", a->panning_strength},
                                    {"autoplay", a->autoplay}, {"loop", a->loop}};
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null()) return;
                        ECS::AudioStreamPlayer2DComponent a;
                        a.stream_path = j.value("stream", std::string());
                        a.bus = j.value("bus", std::string("SFX"));
                        a.volume_db = j.value("volume_db", 0.0f);
                        a.pitch_scale = j.value("pitch_scale", 1.0f);
                        a.max_distance = j.value("max_distance", 900.0f);
                        a.attenuation = j.value("attenuation", 1.0f);
                        a.panning_strength = j.value("panning_strength", 1.0f);
                        a.autoplay = j.value("autoplay", false);
                        a.loop = j.value("loop", false);
                        eng.world().addComponent<ECS::AudioStreamPlayer2DComponent>(e, a);
                    }
                });

                // 15. AudioStreamPlayerComponent (1D Global)
                list.push_back({
                    "audio_player", "AudioStreamPlayer (Global)", "Audio",
                    "Non-positional global music / UI audio stream player.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::AudioStreamPlayerComponent>(e); },
                    [](Engine &eng, ECS::Entity e) { eng.world().addComponent<ECS::AudioStreamPlayerComponent>(e); },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::AudioStreamPlayerComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *a = eng.world().getComponent<ECS::AudioStreamPlayerComponent>(e);
                        if (!a) return Json();
                        return Json{{"stream", a->stream_path}, {"bus", a->bus}, {"volume_db", a->volume_db},
                                    {"pitch_scale", a->pitch_scale}, {"pan", a->pan},
                                    {"autoplay", a->autoplay}, {"loop", a->loop}};
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null()) return;
                        ECS::AudioStreamPlayerComponent a;
                        a.stream_path = j.value("stream", std::string());
                        a.bus = j.value("bus", std::string("Master"));
                        a.volume_db = j.value("volume_db", 0.0f);
                        a.pitch_scale = j.value("pitch_scale", 1.0f);
                        a.pan = j.value("pan", 0.0f);
                        a.autoplay = j.value("autoplay", false);
                        a.loop = j.value("loop", false);
                        eng.world().addComponent<ECS::AudioStreamPlayerComponent>(e, a);
                    }
                });

                // 16. AudioListener3DComponent
                list.push_back({
                    "audio_listener_3d", "AudioListener3D", "Audio",
                    "Marks this spatial node as the active 3D ears for AudioServer.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::AudioListener3DComponent>(e); },
                    [](Engine &eng, ECS::Entity e) { eng.world().addComponent<ECS::AudioListener3DComponent>(e); },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::AudioListener3DComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *l = eng.world().getComponent<ECS::AudioListener3DComponent>(e);
                        return l ? Json{{"current", l->current}} : Json();
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null()) return;
                        ECS::AudioListener3DComponent l;
                        l.current = j.value("current", true);
                        eng.world().addComponent<ECS::AudioListener3DComponent>(e, l);
                    }
                });

                // 17. AudioReactiveComponent
                list.push_back({
                    "audio_reactive", "AudioReactive", "Audio",
                    "Couples real-time AudioServer bus spectrum & beat detection to particles/scale.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::AudioReactiveComponent>(e); },
                    [](Engine &eng, ECS::Entity e) { eng.world().addComponent<ECS::AudioReactiveComponent>(e); },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::AudioReactiveComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *r = eng.world().getComponent<ECS::AudioReactiveComponent>(e);
                        if (!r) return Json();
                        return Json{{"enabled", r->enabled}, {"bus", r->bus}, {"gain", r->gain},
                                    {"smoothing", r->smoothing}, {"drive_particles", r->drive_particles},
                                    {"burst_on_beat", r->burst_on_beat}, {"beat_burst_count", r->beat_burst_count}};
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null()) return;
                        ECS::AudioReactiveComponent r;
                        r.enabled = j.value("enabled", true);
                        r.bus = j.value("bus", std::string("Master"));
                        r.gain = j.value("gain", 1.0f);
                        r.smoothing = j.value("smoothing", 0.25f);
                        r.drive_particles = j.value("drive_particles", true);
                        r.burst_on_beat = j.value("burst_on_beat", true);
                        r.beat_burst_count = j.value("beat_burst_count", 36u);
                        eng.world().addComponent<ECS::AudioReactiveComponent>(e, r);
                    }
                });

                list.push_back(worldComponent<ECS::GaussianSplatComponent>(
                    "gaussian_splat", "3D Gaussian cloud from a PLY, SPLAT or SPZ asset.", "Rendering"));

                // 18. TagComponent
                list.push_back({
                    "tag", "Tag & Layer", "Metadata",
                    "Gameplay / filtering tag string and 32-bit layer index.",
                    [](const Engine &eng, ECS::Entity e) { return eng.world().hasComponent<ECS::TagComponent>(e); },
                    [](Engine &eng, ECS::Entity e) {
                        ECS::TagComponent t;
                        t.tag = "Actor";
                        eng.world().addComponent<ECS::TagComponent>(e, t);
                    },
                    [](Engine &eng, ECS::Entity e) { eng.world().removeComponent<ECS::TagComponent>(e); },
                    [](const Engine &eng, ECS::Entity e) -> Json {
                        const auto *t = eng.world().getComponent<ECS::TagComponent>(e);
                        return t ? Json{{"tag", t->tag}, {"layer", t->layer}} : Json();
                    },
                    [](Engine &eng, ECS::Entity e, const Json &j) {
                        if (j.is_null()) return;
                        ECS::TagComponent t;
                        t.tag = j.value("tag", std::string());
                        t.layer = j.value("layer", 0u);
                        eng.world().addComponent<ECS::TagComponent>(e, t);
                    }
                });

                return list;
            }();
            return kRegistry;
        }

        const ComponentDescriptor *findComponentDescriptor(const std::string &id)
        {
            for (const auto &desc : allComponentDescriptors())
            {
                if (desc.id == id) return &desc;
            }
            // Friendly aliases used by external tools / older scene files.
            std::string canonical = id;
            if (id == "sprite_animation" || id == "sequence" || id == "sequence_animation") canonical = "sprite";
            else if (id == "sequence_frame_animation" || id == "sequence_frame" || id == "frame_animation")
                canonical = "sprite";
            else if (id == "gaussian" || id == ECS::GaussianSplatComponent::kComponentName || id == "GaussianSplatComponent")
                canonical = "gaussian_splat";
            else if (id == "video_player" || id == "video_component")
                canonical = "video";
            else if (id == ECS::CameraCaptureComponent::kComponentName || id == "CameraCaptureComponent")
                canonical = "camera_capture";
            else if (id == ECS::FaceTrackerComponent::kComponentName || id == "FaceTrackerComponent")
                canonical = "face_tracker";
            else if (id == ECS::HandTrackerComponent::kComponentName || id == "HandTrackerComponent")
                canonical = "hand_tracker";
            if (canonical != id)
            {
                for (const auto &desc : allComponentDescriptors())
                    if (desc.id == canonical) return &desc;
            }
            return nullptr;
        }

    } // namespace Editor
} // namespace Genesis
