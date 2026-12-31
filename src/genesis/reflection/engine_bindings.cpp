/*
 * Genesis Render - reflection of the engine types.
 */
#include "reflection/engine_bindings.hpp"
#include "animation/ragdoll.hpp"
#include "animation/skeleton.hpp"
#include "animation/animation_system.hpp"
#include "assets/assets.hpp"
#include "audio/audio.hpp"
#include "engine/engine.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "game/game_storage.hpp"
#include "game/game_ui.hpp"
#include "game/world_2d.hpp"
#include "game/terrain.hpp"
#include "game/ui_layout.hpp"
#include "navigation/nav_components.hpp"
#include "navigation/bt_components.hpp"
#include "scene/prefab.hpp"
#include "physics/physics.hpp"
#include "platform_layer/input_system.hpp"
#include "platform_layer/mobile_viewport.hpp"
#include "renderer/render_system.hpp"
#include "resource/procedural_mesh.hpp"
#include "vision/vision_components.hpp"
#include "vision/vision_types.hpp"

#include <SDL2/SDL.h>

#include <algorithm>
#include <cctype>
#include <cmath>

namespace Genesis
{
    namespace Reflect
    {
        EngineContext &context()
        {
            static EngineContext ctx;
            return ctx;
        }

        //==================================================================
        // Entities / components
        //==================================================================
        Value entityValue(ECS::World *world, ECS::Entity e)
        {
            if (!world || !world->isAlive(e)) return Value();
            auto handle = std::make_shared<EntityHandle>();
            handle->world = world;
            handle->entity = e;
            ObjectRef r;
            r.type = typeOf<EntityHandle>();
            EntityHandle *raw = handle.get();
            r.resolve = [raw]() -> void * { return raw->world && raw->world->isAlive(raw->entity) ? raw : nullptr; };
            r.holder = handle;
            r.identity = ((uint64_t)e.generation << 32) | e.id;
            return Value(r);
        }

        bool entityFromValue(const Value &v, ECS::Entity &out)
        {
            if (const ObjectRef *o = v.asObject())
            {
                if (o->type == typeOf<EntityHandle>() && o->holder)
                {
                    out = static_cast<EntityHandle *>(o->holder.get())->entity;
                    return true;
                }
                return false;
            }
            if (v.isNumber() && context().world)
            {
                out = context().world->entityFromId((ECS::EntityId)v.asInt());
                return out.valid();
            }
            return false;
        }

        namespace
        {
            std::vector<ComponentBinding> &bindingsStorage()
            {
                static std::vector<ComponentBinding> b;
                return b;
            }

            template <typename T>
            Value componentRef(ECS::World *world, ECS::Entity e)
            {
                if (!world || !world->getComponent<T>(e)) return Value();
                ObjectRef r;
                r.type = typeOf<T>();
                r.resolve = [world, e]() -> void * { return world->getComponent<T>(e); };
                r.identity = (((uint64_t)e.generation << 32) | e.id) ^ ((uint64_t)(uintptr_t)r.type << 1);
                return Value(r);
            }

            template <typename T>
            void bindComponent()
            {
                ComponentBinding b;
                b.name = T::kComponentName;
                b.type = typeOf<T>();
                b.has = [](ECS::World &w, ECS::Entity e) { return w.hasComponent<T>(e); };
                b.add = [](ECS::World &w, ECS::Entity e)
                {
                    if (!w.hasComponent<T>(e)) w.addComponent<T>(e, T());
                    return componentRef<T>(&w, e);
                };
                b.get = [](ECS::World &w, ECS::Entity e) { return componentRef<T>(&w, e); };
                b.remove = [](ECS::World &w, ECS::Entity e) { w.removeComponent<T>(e); };
                bindingsStorage().push_back(b);
            }

            template <typename T>
            void bindComponentAlias(const char *alias)
            {
                for (const ComponentBinding &b : bindingsStorage())
                {
                    if (b.name == T::kComponentName)
                    {
                        ComponentBinding copy = b;
                        copy.name = alias;
                        bindingsStorage().push_back(std::move(copy));
                        return;
                    }
                }
            }

            Render::RenderSystem *renderer() { return context().render; }

            Math::Vec3 eulerOf(const ECS::TransformComponent &t) { return t.eulerAnglesDegrees(); }

            int materialIndexOf(Render::Material *m)
            {
                if (!m || !renderer()) return -1;
                if (m->owner != &renderer()->scene())
                {
                    // Materials created outside the library are registered on use.
                    for (size_t i = 0; i < renderer()->scene().materialCount(); ++i)
                        if (renderer()->scene().material((int32_t)i) == m) return (int)i;
                    return -1;
                }
                return m->index;
            }

            std::shared_ptr<Render::Material> meshMaterial(ECS::World &w, ECS::Entity e, int slot)
            {
                Render::RenderSystem *rs = renderer();
                ECS::MeshComponent *mc = w.getComponent<ECS::MeshComponent>(e);
                if (!rs || !mc) return nullptr;
                if (slot >= 0 && (size_t)slot < mc->material_overrides.size() && mc->material_overrides[slot] >= 0)
                    return rs->scene().materialPtr(mc->material_overrides[slot]);
                const Render::RenderSystem::EntityMeshBinding *b = rs->binding(e);
                if (!b || slot < 0 || (size_t)slot >= b->mesh_indices.size()) return nullptr;
                Render::GpuMesh *gm = rs->scene().mesh(b->mesh_indices[slot]);
                return gm ? rs->scene().materialPtr(gm->material_index) : nullptr;
            }

            void setMeshMaterial(ECS::World &w, ECS::Entity e, int slot, const std::shared_ptr<Render::Material> &m)
            {
                Render::RenderSystem *rs = renderer();
                ECS::MeshComponent *mc = w.getComponent<ECS::MeshComponent>(e);
                if (!rs || !mc || !m || slot < 0) return;
                int32_t index = rs->scene().addMaterial(m);
                if ((size_t)slot >= mc->material_overrides.size()) mc->material_overrides.resize((size_t)slot + 1, -1);
                mc->material_overrides[(size_t)slot] = index;
            }
        } // namespace

        const std::vector<ComponentBinding> &componentBindings() { return bindingsStorage(); }

        const ComponentBinding *findComponent(const std::string &name)
        {
            for (const ComponentBinding &b : bindingsStorage())
                if (b.name == name) return &b;
            std::string lower = name;
            std::transform(lower.begin(), lower.end(), lower.begin(),
                           [](unsigned char c) { return (char)std::tolower(c); });
            for (const ComponentBinding &b : bindingsStorage())
            {
                std::string other = b.name;
                std::transform(other.begin(), other.end(), other.begin(),
                                [](unsigned char c) { return (char)std::tolower(c); });
                if (other == lower) return &b;
            }
            return nullptr;
        }

        //==================================================================
        // Mesh assets
        //==================================================================
        MeshAssetPtr createMeshAsset(const std::string &kind, float size, int detail)
        {
            Render::RenderSystem *rs = renderer();
            if (!rs) return nullptr;
            detail = std::max(4, detail);
            size = size > 0.0f ? size : 1.0f;
            MeshData mesh;
            if (kind == "sphere") mesh = Procedural::makeSphere(size * 0.5f, (uint32_t)detail, (uint32_t)std::max(4, detail / 2));
            else if (kind == "plane") mesh = Procedural::makePlane(size, size, 1);
            else if (kind == "torus") mesh = Procedural::makeTorus(size * 0.5f, size * 0.18f, (uint32_t)detail, (uint32_t)std::max(8, detail / 2));
            else if (kind == "cylinder") mesh = Procedural::makeCylinder(size * 0.5f, size, (uint32_t)detail);
            else if (kind == "capsule") mesh = Procedural::makeCapsule(size * 0.3f, size, (uint32_t)detail, (uint32_t)std::max(4, detail / 4));
            else if (kind == "box" || kind == "cube") mesh = Procedural::makeBox(size, size, size);
            else
            {
                GEN_LOG_WARN("[Reflect] unknown mesh kind '%s' (sphere | box | plane | torus | cylinder | capsule)", kind.c_str());
                return nullptr;
            }
            MaterialData mat;
            mat.name = kind + "_material";
            mat.base_color_factor = Math::Color(0.8f, 0.8f, 0.8f, 1.0f);
            mat.metallic_factor = 0.0f;
            mat.roughness_factor = 0.5f;
            auto asset = std::make_shared<MeshAsset>();
            asset->name = kind;
            asset->source_kind = (kind == "cube") ? "box" : kind;
            asset->procedural_size = size;
            asset->procedural_detail = detail;
            asset->model = Procedural::wrapMesh(mesh, mat, kind);
            asset->gpu_meshes = rs->scene().uploadModel(*asset->model, kind);
            return asset;
        }

        MeshAssetPtr loadMeshAsset(const std::string &path)
        {
            Render::RenderSystem *rs = renderer();
            if (!rs) return nullptr;
            std::shared_ptr<ModelData> model = ResourceIO::loadModel(path);
            if (!model) return nullptr;
            auto asset = std::make_shared<MeshAsset>();
            asset->name = ResourceIO::pathFilename(path);
            asset->source_kind = "model";
            asset->source_path = path;
            asset->model = model;
            asset->gpu_meshes = rs->scene().uploadModel(*model, asset->name);
            return asset;
        }

        bool attachMesh(ECS::Entity e, const MeshAssetPtr &mesh, const std::shared_ptr<Render::Material> &material)
        {
            EngineContext &ctx = context();
            if (!ctx.world || !ctx.render || !mesh || !ctx.world->isAlive(e)) return false;
            if (!ctx.world->hasComponent<ECS::TransformComponent>(e)) ctx.world->addComponent<ECS::TransformComponent>(e);
            ECS::MeshComponent mc;
            mc.model = mesh->model;
            mc.source_kind = mesh->source_kind;
            mc.source_path = mesh->source_path;
            mc.procedural_size = mesh->procedural_size;
            mc.procedural_detail = mesh->procedural_detail;
            mc.pick_id = e.id + 1;
            if (material)
            {
                int32_t index = ctx.render->scene().addMaterial(material);
                mc.material_overrides.assign(mesh->model->meshes.size(), index);
            }
            ctx.world->addComponent<ECS::MeshComponent>(e, mc);
            Render::RenderSystem::EntityMeshBinding b;
            b.entity = e;
            b.mesh_indices = mesh->gpu_meshes;
            ctx.render->bindEntityMeshes(b);
            return true;
        }

        Render::RenderTargetId targetFromValue(const Value &v)
        {
            if (v.type() == ValueType::String)
            {
                if (v.asString() == "backbuffer" || v.asString() == "screen") return Render::RenderTargetId::backbuffer();
                return Render::RenderTargetId::camera();
            }
            if (auto rt = Traits<Render::RenderTexturePtr>::from(v)) return Render::RenderTargetId::of(rt);
            return Render::RenderTargetId::camera();
        }

        //==================================================================
        // Registration
        //==================================================================
        namespace
        {
            std::vector<std::string> names(std::initializer_list<const char *> list)
            {
                std::vector<std::string> out;
                for (const char *n : list) out.push_back(n);
                return out;
            }

            Math::Color colorArg(const Value &v, const Math::Color &fallback)
            {
                return v.isNil() ? fallback : v.asColor();
            }
            float floatArg(const Value &v, float fallback) { return v.isNil() ? fallback : (float)v.asFloat(); }

            template <typename T>
            ClassBuilder<T> registerAudioPlayer(const char *name, const char *description)
            {
                return registerClass<T>(name, description)
                    .property("stream_path", &T::stream_path)
                    .property("bus", &T::bus)
                    .property("volume_db", &T::volume_db).range(-80.0f, 24.0f)
                    .property("pitch_scale", &T::pitch_scale).range(0.1f, 4.0f)
                    .property("autoplay", &T::autoplay)
                    .property("loop", &T::loop)
                    .property("playing", &T::playing)
                    .property("paused", &T::paused)
                    .readonly("position", [](T &p) { return p.playback_position; })
                    .method("play", [](T &p, Value from_sec)
                            {
                                p.seek_to_seconds = std::max(0.0, from_sec.asFloat());
                                p.play_requested = true;
                                p.playing = true;
                                p.paused = false;
                            })
                    .method("stop", [](T &p)
                            {
                                p.play_requested = false;
                                p.playing = false;
                                p.seek_to_seconds = -1.0;
                                if (p.autoplay) p.autoplay_consumed = true;
                            })
                    .method("seek", [](T &p, double sec) { p.seek_to_seconds = std::max(0.0, sec); });
            }

            std::string resolveScriptAssetPath(const std::string &path)
            {
                if (path.empty()) return {};
                if (ResourceIO::fileExists(path)) return path;
                Engine *eng = Reflect::context().engine;
                if (eng)
                {
                    if (!eng->packageRoot().empty())
                    {
                        std::string candidate = ResourceIO::joinPath(eng->packageRoot(), path);
                        if (ResourceIO::fileExists(candidate)) return candidate;
                    }
                    if (!eng->config().asset_dir.empty())
                    {
                        std::string candidate = ResourceIO::joinPath(eng->config().asset_dir, path);
                        if (ResourceIO::fileExists(candidate)) return candidate;
                    }
                }
                return path;
            }

            Render::Blend2D blend2DArg(const Value &v)
            {
                if (v.type() != ValueType::String) return Render::Blend2D::Alpha;
                const std::string s = v.asString();
                if (s == "additive" || s == "add") return Render::Blend2D::Additive;
                if (s == "premultiplied" || s == "premul") return Render::Blend2D::Premultiplied;
                return Render::Blend2D::Alpha;
            }

            // A transform argument: mat4, or vec3 position.
            Math::Mat4 transformArg(const Value &v)
            {
                if (v.type() == ValueType::Mat4) return v.asMat4();
                if (v.type() == ValueType::Vec3 || v.type() == ValueType::Vec2) return Math::Mat4::translate(v.asVec3());
                return Math::Mat4::identity();
            }

            Render::PostEffect effectArg(const Value &v)
            {
                Render::PostEffect e = Render::PostEffect::None;
                if (v.type() == ValueType::String) Render::postEffectFromName(v.asString(), e);
                else if (v.isNumber() && v.asInt() >= 0 && v.asInt() < (int64_t)Render::PostEffect::Count) e = (Render::PostEffect)v.asInt();
                return e;
            }

            Render::CameraEvent eventArg(const Value &v)
            {
                Render::CameraEvent e = Render::CameraEvent::AfterPost;
                if (v.type() == ValueType::String) Render::cameraEventFromName(v.asString(), e);
                else if (v.isNumber() && v.asInt() >= 0 && v.asInt() < (int64_t)Render::CameraEvent::Count) e = (Render::CameraEvent)v.asInt();
                return e;
            }

            Text::TextAlign alignArg(const Value &v, Text::TextAlign fallback)
            {
                if (v.type() == ValueType::String)
                {
                    if (v.asString() == "center" || v.asString() == "centre") return Text::TextAlign::Center;
                    if (v.asString() == "right") return Text::TextAlign::Right;
                    if (v.asString() == "left") return Text::TextAlign::Left;
                }
                if (v.isNumber()) return (Text::TextAlign)std::clamp<int64_t>(v.asInt(), 0, 2);
                return fallback;
            }

            bool slotArg(const Value &v, Render::TextureSlot &slot)
            {
                if (v.type() == ValueType::String) return Render::textureSlotFromName(v.asString(), slot);
                if (v.isNumber() && v.asInt() >= 0 && v.asInt() < (int64_t)Render::TextureSlot::Count)
                {
                    slot = (Render::TextureSlot)v.asInt();
                    return true;
                }
                return false;
            }

            SDL_Scancode keyArg(const std::string &name)
            {
                if (name == "ctrl") return SDL_SCANCODE_LCTRL;
                if (name == "shift") return SDL_SCANCODE_LSHIFT;
                if (name == "alt") return SDL_SCANCODE_LALT;
                if (SDL_strcasecmp(name.c_str(), "esc") == 0) return SDL_SCANCODE_ESCAPE;
                // SDL calls the main Enter key "Return"; manifests, Lua and
                // the Player's playtest input accept both spellings.
                if (SDL_strcasecmp(name.c_str(), "enter") == 0) return SDL_SCANCODE_RETURN;
                return SDL_GetScancodeFromName(name.c_str());
            }

            void registerMath()
            {
                Registry &r = Registry::instance();
                r.addFunction(makeFunction("vec2", [](float x, float y) { return Math::Vec2(x, y); }, "vec2 constructor"));
                r.addFunction(makeFunction("vec3", [](float x, float y, float z) { return Math::Vec3(x, y, z); }, "vec3 constructor"));
                r.addFunction(makeFunction("vec4", [](float x, float y, float z, float w) { return Math::Vec4(x, y, z, w); }, "vec4 constructor"));
                r.addFunction(makeFunction("color", [](Value rr, Value g, Value b, Value a)
                                           {
                                               return Math::Color((float)rr.asFloat(), (float)g.asFloat(), (float)b.asFloat(),
                                                                  a.isNil() ? 1.0f : (float)a.asFloat());
                                           }, "color(r, g, b, [a=1]) - linear RGBA"));
                r.addFunction(makeFunction("euler", [](float pitch, float yaw, float roll)
                                           { return Math::Quat::fromEulerYXZ(Math::toRadians(yaw), Math::toRadians(pitch), Math::toRadians(roll)); },
                                           "quaternion from pitch / yaw / roll in degrees"));
                r.addFunction(makeFunction("axis_angle", [](Math::Vec3 axis, float degrees)
                                           { return Math::Quat::fromAxisAngle(Math::normalize(axis), Math::toRadians(degrees)); },
                                           "quaternion from an axis and an angle in degrees"));
                r.addFunction(makeFunction("look_rotation", [](Math::Vec3 forward, Value up)
                                           { return Math::Quat::lookRotation(Math::normalize(forward), up.isNil() ? Math::Vec3(0, 1, 0) : up.asVec3()); },
                                           "quaternion looking along `forward`"));
                r.addFunction(makeFunction("trs", [](Math::Vec3 t, Value rot, Value scale)
                                           {
                                               Math::Quat q = rot.isNil() ? Math::Quat::identity() : rot.asQuat();
                                               Math::Vec3 s = scale.isNil() ? Math::Vec3(1.0f) : scale.asVec3();
                                               return Math::Mat4::compose(t, q, s);
                                           }, "mat4 from translation, rotation (quat or euler vec3) and scale"));
            }

            void registerEcs()
            {
                registerClass<EntityHandle>("Entity", "Handle to an ECS entity (validated on every access)")
                    .readonly("id", [](EntityHandle &h) { return (int64_t)h.entity.id; })
                    .property("name", [](EntityHandle &h) { return h.world->entityName(h.entity); },
                              [](EntityHandle &h, std::string n) { h.world->setEntityName(h.entity, n); })
                    .property("parent", [](EntityHandle &h) { return h.world->parentOf(h.entity); },
                              [](EntityHandle &h, ECS::Entity p) { h.world->setParent(h.entity, p); })
                    .readonly("children", [](EntityHandle &h) { return h.world->childrenOf(h.entity); })
                    .method("has", [](EntityHandle &h, std::string comp)
                            {
                                const ComponentBinding *b = findComponent(comp);
                                return b && b->has(*h.world, h.entity);
                            }, "true when the entity has the named component")
                    .method("add", [](EntityHandle &h, std::string comp)
                            {
                                const ComponentBinding *b = findComponent(comp);
                                return b ? b->add(*h.world, h.entity) : Value();
                            }, "adds (or returns) the named component")
                    .method("get", [](EntityHandle &h, std::string comp)
                            {
                                const ComponentBinding *b = findComponent(comp);
                                return b ? b->get(*h.world, h.entity) : Value();
                            }, "returns the named component or nil")
                    .method("remove", [](EntityHandle &h, std::string comp)
                            {
                                if (const ComponentBinding *b = findComponent(comp)) b->remove(*h.world, h.entity);
                            })
                    .method("components", [](EntityHandle &h)
                            {
                                std::vector<std::string> out;
                                for (const ComponentBinding &b : componentBindings())
                                    if (b.has(*h.world, h.entity)) out.push_back(b.name);
                                return out;
                            })
                    .method("destroy", [](EntityHandle &h) { h.world->destroyEntity(h.entity); })
                    .method("setMesh", [](EntityHandle &h, MeshAssetPtr mesh, std::shared_ptr<Render::Material> material)
                            {
                                if (!attachMesh(h.entity, mesh, material)) return false;
                                if (mesh->model && mesh->model->has_morph_targets)
                                    if (auto *engine = context().engine; engine && engine->hasAnimation())
                                        engine->animation().setupModel(*h.world, h.entity);
                                return true;
                            },
                            "renders `mesh` (MeshAsset) with an optional Material on this entity")
                    .method("setMaterial", [](EntityHandle &h, std::shared_ptr<Render::Material> m, Value slot)
                            {
                                ECS::MeshComponent *mc = h.world->getComponent<ECS::MeshComponent>(h.entity);
                                if (!mc || !mc->model) return;
                                if (slot.isNil())
                                    for (size_t i = 0; i < mc->model->meshes.size(); ++i) setMeshMaterial(*h.world, h.entity, (int)i, m);
                                else setMeshMaterial(*h.world, h.entity, (int)slot.asInt(), m);
                            }, "assigns a Material to every sub mesh, or to `slot`")
                    .method("material", [](EntityHandle &h, Value slot)
                            { return meshMaterial(*h.world, h.entity, slot.isNil() ? 0 : (int)slot.asInt()); })
                    .method("lookAt", [](EntityHandle &h, Math::Vec3 target)
                            {
                                ECS::TransformComponent *t = h.world->getComponent<ECS::TransformComponent>(h.entity);
                                if (!t) return;
                                Math::Vec3 dir = target - t->position;
                                if (Math::lengthSquared(dir) < 1e-10f) return;
                                t->rotation = Math::Quat::lookRotation(Math::normalize(dir), Math::Vec3(0, 1, 0));
                                t->local_dirty = true;
                            }, "rotates the transform so -Z points at `target`")
                    .dynamic([](EntityHandle &h, const std::string &key, Value &out)
                             {
                                 const ComponentBinding *b = findComponent(key);
                                 if (!b) return false;
                                 out = b->get(*h.world, h.entity);
                                 return true;
                             },
                             [](EntityHandle &h)
                             {
                                 std::vector<std::string> out;
                                 for (const ComponentBinding &b : componentBindings())
                                     if (b.has(*h.world, h.entity)) out.push_back(b.name);
                                 return out;
                             });

                registerClass<ECS::World>("World", "The ECS world (entities, components, hierarchy)")
                    .readonly("name", [](ECS::World &w) { return w.name(); })
                    .readonly("entity_count", [](ECS::World &w) { return (int64_t)w.entityCount(); })
                    .method("create", [](ECS::World &w, Value name)
                            {
                                ECS::Entity e = w.createEntity(name.isNil() ? "Entity" : name.asString());
                                w.addComponent<ECS::TransformComponent>(e);
                                return entityValue(&w, e);
                            }, "creates an entity (with a Transform)")
                    .method("find", [](ECS::World &w, std::string name)
                            {
                                ECS::Entity e = w.findEntity(name);
                                return e.valid() ? entityValue(&w, e) : Value();
                            }, "first entity with the given name, or nil")
                    .method("entity", [](ECS::World &w, int64_t id) { return entityValue(&w, w.entityFromId((ECS::EntityId)id)); })
                    .method("destroy", [](ECS::World &w, ECS::Entity e) { w.destroyEntity(e); })
                    .method("entities", [](ECS::World &w)
                            {
                                std::vector<Value> out;
                                for (ECS::Entity e : w.entities()) out.push_back(entityValue(&w, e));
                                return Value::list(out);
                            })
                    .method("each", [](ECS::World &w, std::string comp)
                            {
                                std::vector<Value> out;
                                const ComponentBinding *b = findComponent(comp);
                                if (b)
                                    for (ECS::Entity e : w.entities())
                                        if (b->has(w, e)) out.push_back(entityValue(&w, e));
                                return Value::list(out);
                            }, "entities that have the named component");

                using T = ECS::TransformComponent;
                registerClass<T>("Transform", "Local TRS transform (world matrix maintained by TransformSystem)")
                    .property("position", [](T &t) { return t.position; }, [](T &t, Math::Vec3 v) { t.setPosition(v); })
                    .property("rotation", [](T &t) { return t.rotation; }, [](T &t, Math::Quat q) { t.rotation = q.normalized(); t.local_dirty = true; })
                    .property("euler", eulerOf, [](T &t, Math::Vec3 e) { t.setEulerDegrees(e.x, e.y, e.z); }, "pitch / yaw / roll in degrees")
                    .property("scale", [](T &t) { return t.scale; }, [](T &t, Math::Vec3 v) { t.setScale(v); })
                    .readonly("world_position", [](T &t) { return t.worldPosition(); })
                    .readonly("forward", [](T &t) { return t.forward(); })
                    .readonly("right", [](T &t) { return t.right(); })
                    .readonly("up", [](T &t) { return t.up(); })
                    .readonly("world_matrix", [](T &t) { return t.world_matrix; })
                    .method("translate", [](T &t, Math::Vec3 d) { t.setPosition(t.position + d); })
                    .method("rotate", [](T &t, Math::Vec3 degrees)
                            {
                                Math::Quat q = Math::Quat::fromEulerYXZ(Math::toRadians(degrees.y), Math::toRadians(degrees.x), Math::toRadians(degrees.z));
                                t.rotation = (t.rotation * q).normalized();
                                t.local_dirty = true;
                            }, "applies a local rotation given as pitch / yaw / roll degrees")
                    .method("lookAt", [](T &t, Math::Vec3 target)
                            {
                                Math::Vec3 dir = target - t.position;
                                if (Math::lengthSquared(dir) < 1e-10f) return;
                                t.rotation = Math::Quat::lookRotation(Math::normalize(dir), Math::Vec3(0, 1, 0));
                                t.local_dirty = true;
                            });
                bindComponent<T>();

                using Cam = ECS::CameraComponent;
                registerClass<Cam>("Camera", "Perspective / orthographic camera")
                    .property("fov", &Cam::fov_degrees).range(5.0f, 150.0f)
                    .property("near", &Cam::near_plane).range(0.001f, 10.0f)
                    .property("far", &Cam::far_plane).range(1.0f, 5000.0f)
                    .property("orthographic", &Cam::orthographic)
                    .property("ortho_size", &Cam::ortho_size).range(0.1f, 200.0f)
                    .property("aspect_override", &Cam::aspect_override).range(0.0f, 4.0f)
                    .property("active", &Cam::active)
                    .property("clear_color", &Cam::clear_color);
                bindComponent<Cam>();

                using L = ECS::LightComponent;
                registerClass<L>("Light", "Directional / point / spot light")
                    .enumProperty("type", names({"directional", "point", "spot"}), [](L &l) { return (int)l.type; },
                                  [](L &l, int v) { l.type = (ECS::LightType)v; })
                    .property("color", &L::color)
                    .property("intensity", &L::intensity).range(0.0f, 100.0f)
                    .property("range", &L::range).range(0.1f, 200.0f)
                    .property("inner_angle", &L::spot_inner_degrees).range(1.0f, 89.0f)
                    .property("outer_angle", &L::spot_outer_degrees).range(1.0f, 90.0f)
                    .property("active", &L::active);
                bindComponent<L>();

                using M = ECS::MeshComponent;
                registerClass<M>("Mesh", "Renderable model reference")
                    .property("visible", &M::visible)
                    .readonly("model", [](M &m) { return m.model ? m.model->name : std::string(); })
                    .readonly("importer", [](M &m) { return m.model ? m.model->importer : std::string(); })
                    .readonly("mesh_count", [](M &m) { return (int64_t)(m.model ? m.model->meshes.size() : 0); });
                bindComponent<M>();

                using Env = ECS::EnvironmentComponent;
                registerClass<Env>("Environment", "Skybox + image based lighting source")
                    .property("hdr", &Env::hdr_equirect_path, "equirectangular .hdr (empty = procedural sky)")
                    .property("intensity", &Env::env_intensity).range(0.0f, 8.0f)
                    .property("rotation", &Env::env_rotation_degrees).range(0.0f, 360.0f)
                    .property("skybox", &Env::show_skybox)
                    .property("ibl", &Env::use_ibl)
                    .property("cubemap_size", &Env::cubemap_size)
                    .method("rebake", [](Env &e) { e.ibl_dirty = true; }, "re-bakes the IBL cubemaps next frame");
                bindComponent<Env>();

                using Tx = ECS::TextComponent;
                registerClass<Tx>("Text", "SDF text label (world space or screen space)")
                    .property("text", &Tx::text)
                    .property("size", &Tx::size).range(0.01f, 200.0f)
                    .property("color", &Tx::color)
                    .property("outline", &Tx::outline).range(0.0f, 0.4f)
                    .property("outline_color", &Tx::outline_color)
                    .property("offset", &Tx::offset)
                    .enumProperty("align", names({"left", "center", "right"}), [](Tx &t) { return (int)t.align; },
                                  [](Tx &t, int v) { t.align = (uint32_t)v; })
                    .property("billboard", &Tx::billboard)
                    .property("screen_space", &Tx::screen_space)
                    .property("depth_test", &Tx::depth_test)
                    .property("visible", &Tx::visible);
                bindComponent<Tx>();

                using Sc = ECS::ScriptComponent;
                registerClass<Sc>("Script", "Lua script attached to the entity")
                    .property("path", &Sc::script_path)
                    .property("code", &Sc::inline_code)
                    .property("enabled", &Sc::enabled)
                    .readonly("loaded", [](Sc &s) { return s.loaded; });
                bindComponent<Sc>();

                using CC = ECS::CameraControllerComponent;
                registerClass<CC>("CameraController", "Orbit / fly camera controller")
                    .enumProperty("mode", names({"orbit", "fly", "none"}), [](CC &c) { return (int)c.mode; },
                                  [](CC &c, int v) { c.mode = (CC::Mode)v; })
                    .property("target", &CC::orbit_target)
                    .property("distance", &CC::orbit_distance).range(0.2f, 200.0f)
                    .property("yaw", &CC::orbit_yaw_degrees).range(-360.0f, 360.0f)
                    .property("pitch", &CC::orbit_pitch_degrees).range(-89.0f, 89.0f)
                    .property("move_speed", &CC::move_speed).range(0.1f, 50.0f);
                bindComponent<CC>();

                using GS = ECS::GaussianSplatComponent;
                registerClass<GS>("GaussianSplat", "3D Gaussian Splatting point cloud (anisotropic EWA)")
                    .property("path", &GS::source_path, "path to a 3DGS asset (.ply / .splat / .spz)")
                    .property("visible", &GS::visible)
                    .property("size_scale", &GS::size_scale).range(0.05f, 10.0f)
                    .property("opacity_scale", &GS::opacity_scale).range(0.0f, 4.0f)
                    .property("max_screen_radius", &GS::max_screen_radius).range(2.0f, 8192.0f)
                    .property("max_splats", &GS::max_splats)
                    .property("lod_distance", &GS::lod_distance).range(0.0f, 1e6f)
                    .property("large_splat_sigma", &GS::large_splat_sigma).range(1.5f, 3.33f)
                    .property("sort", &GS::sort)
                    .property("colored", &GS::colored)
                    .property("anisotropic", &GS::anisotropic)
                    .property("evaluate_sh", &GS::evaluate_sh)
                    .property("depth_test", &GS::depth_test)
                    .property("srgb_to_linear", &GS::srgb_to_linear)
                    .property("eps2d", &GS::eps2d).range(0.001f, 4.0f)
                    .property("near_plane", &GS::near_plane).range(0.0001f, 10.0f)
                    .property("alpha_cutoff", &GS::alpha_cutoff).range(0.0001f, 0.5f)
                    .property("max_alpha", &GS::max_alpha).range(0.05f, 1.0f)
                    .property("tint", &GS::tint);
                bindComponent<GS>();

                using Tag = ECS::TagComponent;
                registerClass<Tag>("Tag", "Free-form tag / layer")
                    .property("tag", &Tag::tag)
                    .property("layer", &Tag::layer);
                bindComponent<Tag>();

                using Terrain = ECS::Terrain3DComponent;
                registerClass<Terrain>("Terrain3D", "Camera-centered terrain, vegetation and collision")
                    .property("enabled", &Terrain::enabled)
                    .property("vegetation", &Terrain::vegetation)
                    .property("collision", &Terrain::collision)
                    .property("seed", [](Terrain &t) { return t.seed; }, [](Terrain &t,int v) { t.seed = std::clamp(v,0,1000000); })
                    .property("radius", [](Terrain &t) { return t.radius; }, [](Terrain &t,int v) { t.radius = std::clamp(v,1,4); })
                    .property("budget", [](Terrain &t) { return t.budget; }, [](Terrain &t,int v) { t.budget = std::clamp(v,1,12); })
                    .property("density", [](Terrain &t) { return t.density; }, [](Terrain &t,int v) { t.density = std::clamp(v,0,64); })
                    .property("amplitude", [](Terrain &t) { return t.amplitude; }, [](Terrain &t,float v) { if (std::isfinite(v)) t.amplitude = std::clamp(v,0.f,16.f); })
                    .readonly("center_x", [](Terrain &t) { return t.center.first; })
                    .readonly("center_z", [](Terrain &t) { return t.center.second; })
                    .readonly("tiles", [](Terrain &t) { return t.visible_tiles; })
                    .readonly("trees", [](Terrain &t) { return t.trees; })
                    .readonly("pending", [](Terrain &t) { return t.pending; })
                    .readonly("loaded", [](Terrain &t) { return t.total_loaded; })
                    .readonly("evicted", [](Terrain &t) { return t.total_evicted; });
                bindComponent<Terrain>();

                using Grid2D = ECS::TileMapComponent;
                registerClass<Grid2D>("TileMap", "2D tile layer, one-based atlas IDs")
                    .readonly("columns", [](Grid2D &m) { return m.columns; })
                    .readonly("rows", [](Grid2D &m) { return m.rows; })
                    .readonly("tile_size", [](Grid2D &m) { return m.tile_size; })
                    .readonly("one_way_id", [](Grid2D &m) { return m.one_way_id; })
                    .property("solid", &Grid2D::solid)
                    .property("visible", &Grid2D::visible)
                    .property("texture", &Grid2D::texture);
                bindComponent<Grid2D>();

                using Cam2D = ECS::Camera2DComponent;
                registerClass<Cam2D>("Camera2D", "Orthographic 2D view")
                    .property("active", &Cam2D::active)
                    .property("follow", &Cam2D::follow)
                    .property("zoom", [](Cam2D &c) { return c.zoom; }, [](Cam2D &c, float z) {
                        if (std::isfinite(z)) c.zoom = std::clamp(z, 0.05f, 100.f);
                    })
                    .readonly("view_height", [](Cam2D &c) { return c.view_height; });
                bindComponent<Cam2D>();

                using Body2D = ECS::Body2DComponent;
                registerClass<Body2D>("Physics2D", "Axis-aligned arcade body or trigger")
                    .property("sensor", &Body2D::sensor)
                    .property("visible", &Body2D::visible)
                    .property("texture", &Body2D::texture)
                    .readonly("position", [](Body2D &b) { return b.location(); })
                    .readonly("grounded", [](Body2D &b) { return b.grounded; });
                bindComponent<Body2D>();

                using UIL = ECS::UILayoutComponent;
                registerClass<UIL>("UILayout", "Responsive 2D UI anchor/container layout")
                    .property("anchor_min", &UIL::anchor_min)
                    .property("anchor_max", &UIL::anchor_max)
                    .property("pivot", &UIL::pivot)
                    .property("offset", &UIL::offset)
                    .property("max_offset", &UIL::max_offset)
                    .property("size", &UIL::size)
                    .enumProperty("layout", names({"free", "vertical", "horizontal", "grid"}),
                                  [](UIL &l) { return (int)l.layout; },
                                  [](UIL &l, int v) { l.layout = (ECS::UILayoutMode)std::clamp(v, 0, 3); })
                    .enumProperty("align", names({"start", "center", "end", "stretch"}),
                                  [](UIL &l) { return (int)l.align; },
                                  [](UIL &l, int v) { l.align = (ECS::UIAlign)std::clamp(v, 0, 3); })
                    .property("padding", &UIL::padding)
                    .property("spacing", &UIL::spacing)
                    .property("columns", &UIL::columns)
                    .property("flex_grow", &UIL::flex_grow)
                    .property("clip_children", &UIL::clip_children)
                    .property("scrollable", &UIL::scrollable)
                    .property("z_index", &UIL::z_index)
                    .property("visible", &UIL::visible)
                    .readonly("rect", [](UIL &l) { return l.rect; })
                    .readonly("scroll_y", [](UIL &l) { return l.scroll_y; })
                    .readonly("content_height", [](UIL &l) { return l.content_height; });
                bindComponent<UIL>();

                using UIW = ECS::UIWidgetComponent;
                registerClass<UIW>("UIWidget", "Interactive 2D UI control (panel/label/button/image/progress/toggle/slider/input)")
                    .enumProperty("kind",
                                  names({"panel", "label", "button", "image", "progress_bar", "toggle", "slider", "text_input"}),
                                  [](UIW &w) { return (int)w.kind; },
                                  [](UIW &w, int v) { w.kind = (ECS::UIWidgetKind)std::clamp(v, 0, 7); })
                    .property("id", &UIW::id)
                    .property("interactable", &UIW::interactable)
                    .property("text", &UIW::text)
                    .property("placeholder", &UIW::placeholder)
                    .property("texture", &UIW::texture)
                    .property("checked", &UIW::checked)
                    .property("value", &UIW::value)
                    .property("min_value", &UIW::min_value)
                    .property("max_value", &UIW::max_value)
                    .property("step", &UIW::step)
                    .property("font_size", &UIW::font_size)
                    .property("bg_color", &UIW::bg_color)
                    .property("accent_color", &UIW::accent_color)
                    .property("text_color", &UIW::text_color)
                    .readonly("hovered", [](UIW &w) { return w.hovered; })
                    .readonly("clicked", [](UIW &w) { return w.clicked; })
                    .readonly("changed", [](UIW &w) { return w.changed; })
                    .readonly("submitted", [](UIW &w) { return w.submitted; })
                    .readonly("focused", [](UIW &w) { return w.focused; });
                bindComponent<UIW>();

                using PF = ECS::PrefabInstanceComponent;
                registerClass<PF>("PrefabInstance", "Linked .prefab.json instance root")
                    .readonly("source", [](PF &p) { return p.source; });
                bindComponent<PF>();

                const auto mediaIndex = [](int64_t n) {
                    return static_cast<uint32_t>(std::clamp<int64_t>(n, 0, UINT32_MAX));
                };
                constexpr auto mediaSize = "Set size to a single width in screen pixels or world units; "
                                           "height follows the aspect ratio.";
                constexpr auto mediaPosition = "Top-left corner in screen pixels (x, y); z is ignored. Use z_index for ordering.";
                using SA = ECS::SpriteAnimationComponent;
                const auto setSpritePath = [](std::string SA::*member) {
                    return [member](SA &s, const std::string &path) {
                        if (s.*member == path) return;
                        s.*member = path;
                        s.initial_frame = s.frame = s.frame_id = s.last_frame = s.last_frame_id = 0;
                        s.time = 0.f;
                        s.pingpong_dir = 1;
                    };
                };
                const auto sequencePath = [](SA &s) { return s.sequence; };
                const auto seekSprite = [mediaIndex](SA &s, int64_t n) {
                    s.frame = s.frame_id = mediaIndex(n);
                    s.time = 0.f;
                    s.pingpong_dir = 1;
                };
                registerClass<SA>("SpriteAnimation", "2D sprite-sheet / sequence-frame animation")
                    .property("texture", [](SA &s) { return s.texture; }, setSpritePath(&SA::texture))
                    .property("sequence", sequencePath, setSpritePath(&SA::sequence))
                    .property("sequence_animation", sequencePath, setSpritePath(&SA::sequence))
                    .property("columns", &SA::columns)
                    .property("rows", &SA::rows)
                    .property("frame_count", &SA::frame_count)
                    .property("fps", &SA::fps).range(-1.0f, 240.0f)
                    .property("use_sequence_loop", &SA::use_sequence_loop)
                    .property("speed", &SA::speed).range(0.0f, 10.0f)
                    .enumProperty("play_mode", names({"loop", "pingpong", "once", "reverse"}),
                                  [](SA &s) { return (int)s.play_mode; },
                                  [](SA &s, int v) { s.play_mode = (ECS::SpritePlayMode)std::clamp(v, 0, 3); s.loop = v == 0; s.use_sequence_loop = false; })
                    .enumProperty("playmode", names({"loop", "pingpong", "once", "reverse"}),
                                 [](SA &s) { return (int)s.play_mode; },
                                 [](SA &s, int v) { s.play_mode = (ECS::SpritePlayMode)std::clamp(v, 0, 3); s.loop = v == 0; s.use_sequence_loop = false; })
                    .property("frame_rate", &SA::fps)
                    .property("playback_speed", &SA::speed)
                    .property("loop", &SA::loop)
                    .property("playing", &SA::playing)
                    .property("screen_space", &SA::screen_space)
                    .property("size", &SA::size, mediaSize).range(0.01f, 4096.0f)
                    .property("screen_position", &SA::screen_position, mediaPosition)
                    .property("rotation_degrees", &SA::rotation_degrees)
                    .property("z_index", &SA::z_index)
                    .property("tint", &SA::tint)
                    .property("depth_test", &SA::depth_test)
                    .property("billboard", &SA::billboard)
                    .property("visible", &SA::visible)
                    .property("flip_h", &SA::flip_h)
                    .property("flip_v", &SA::flip_v)
                    .property("start_frame", &SA::start_frame)
                    .property("end_frame", &SA::end_frame)
                    .property("initial_frame", [](SA &s) { return s.initial_frame; },
                              [seekSprite](SA &s, int64_t n) { seekSprite(s, n); s.initial_frame = s.frame_id; })
                    .property("frame", [](SA &s) { return s.frame; }, seekSprite)
                    .property("frame_id", [](SA &s) { return s.frame_id; }, seekSprite)
                    .readonly("last_frame", [](SA &s) { return s.last_frame; })
                    .readonly("last_frame_id", [](SA &s) { return s.last_frame_id; })
                    .readonly("tree_visible", [](SA &s) { return s.tree_visible; })
                    .readonly("time", [](SA &s) { return s.time; });
                bindComponent<SA>();
                bindComponentAlias<SA>("Sprite");
                bindComponentAlias<SA>("FrameAnimation");
                bindComponentAlias<SA>("frame_animation");
                bindComponentAlias<SA>("SequenceFrameAnimation");
                bindComponentAlias<SA>("SpriteSequence");
                bindComponentAlias<SA>("SequenceFrame");
                bindComponentAlias<SA>("sequence_frame");
                bindComponentAlias<SA>("Sequence");
                bindComponentAlias<SA>("SequenceAnimation");
                bindComponentAlias<SA>("sequence_animation");

                using VD = ECS::VideoComponent;
                const auto videoPath = [](VD &v) { return v.path; };
                const auto setVideoPath = [](VD &v, const std::string &path) {
                    if (v.path == path) return;
                    v.path = path;
                    v.initial_frame = v.frame_id = v.last_frame_id = 0;
                    v.position = 0.f;
                    v.playback_id = 0;
                };
                const auto videoSpeed = [](VD &v) { return v.speed; };
                const auto setVideoSpeed = [](VD &v, float speed) { v.speed = std::max(0.f, speed); };
                const auto videoFrame = [](VD &v) { return v.frame_id; };
                const auto seekVideo = [mediaIndex](VD &v, int64_t n) { v.frame_id = mediaIndex(n); };
                registerClass<VD>("Video", "In-process video playback component")
                    .property("path", videoPath, setVideoPath)
                    .property("source", videoPath, setVideoPath)
                    .property("video", videoPath, setVideoPath)
                    .property("video_path", videoPath, setVideoPath)
                    .property("poster", &VD::poster)
                    .property("autoplay", &VD::autoplay)
                    .property("playing", &VD::playing)
                    .property("loop", &VD::loop)
                    .property("looping", &VD::loop)
                    .enumProperty("play_mode", names({"once", "loop"}), [](VD &v) { return int(v.loop); },
                                  [](VD &v, int mode) { v.loop = mode == 1; })
                    .property("speed", videoSpeed, setVideoSpeed).range(0.0f, 10.0f)
                    .property("playback_speed", videoSpeed, setVideoSpeed)
                    .property("initial_frame", [](VD &v) { return v.initial_frame; },
                              [mediaIndex](VD &v, int64_t n) { v.initial_frame = v.frame_id = mediaIndex(n); })
                    .property("frame", videoFrame, seekVideo)
                    .property("frame_id", videoFrame, seekVideo)
                    .property("audio_enabled", &VD::audio_enabled)
                    .property("play_audio", &VD::audio_enabled)
                    .property("volume", [](VD &v) { return v.volume; },
                              [](VD &v, float volume) { v.volume = std::clamp(volume, 0.f, 1.f); }).range(0.f, 1.f)
                    .property("bus", &VD::bus)
                    .property("max_dimension", [](VD &v) { return v.max_dimension; },
                              [mediaIndex](VD &v, int64_t n) { v.max_dimension = mediaIndex(n); },
                              "Longest output edge in pixels (0 = native)")
                    .property("screen_space", &VD::screen_space)
                    .property("size", &VD::size, mediaSize).range(0.01f, 4096.0f)
                    .property("keep_aspect", &VD::keep_aspect, "Use the video aspect ratio; false draws a square.")
                    .property("screen_position", &VD::screen_position, mediaPosition)
                    .property("rotation_degrees", &VD::rotation_degrees)
                    .property("z_index", &VD::z_index)
                    .property("tint", &VD::tint)
                    .property("billboard", &VD::billboard)
                    .property("depth_test", &VD::depth_test)
                    .property("visible", &VD::visible)
                    .property("flip_h", &VD::flip_h)
                    .property("flip_v", &VD::flip_v)
                    .readonly("tree_visible", [](VD &v) { return v.tree_visible; })
                    .readonly("last_frame_id", [](VD &v) { return v.last_frame_id; })
                    .readonly("position", [](VD &v) { return v.position; })
                    .readonly("duration", [](VD &v) { return v.duration; })
                    .readonly("width", [](VD &v) { return (int64_t)v.width; })
                    .readonly("height", [](VD &v) { return (int64_t)v.height; })
                    .readonly("fps", [](VD &v) { return v.fps; })
                    .readonly("has_video", [](VD &v) { return v.has_video; })
                    .readonly("has_audio", [](VD &v) { return v.has_audio; })
                    .readonly("decoding", [](VD &v) { return v.decoding; })
                    .readonly("uploaded_frames", [](VD &v) { return (int64_t)v.uploaded_frames; })
                    .readonly("last_error", [](VD &v) { return v.last_error; });
                bindComponent<VD>();
                bindComponentAlias<VD>("VideoPlayer");
                bindComponentAlias<VD>("video_player");

                using VA = ECS::VertexAnimationComponent;
                registerClass<VA>("VertexAnimation", "3D vertex animation driven by a compute shader")
                    .property("shader", &VA::shader)
                    .property("amplitude", &VA::amplitude).range(0.0f, 4.0f)
                    .property("frequency", &VA::frequency).range(0.0f, 20.0f)
                    .property("speed", &VA::speed).range(0.0f, 20.0f)
                    .property("enabled", &VA::enabled);
                bindComponent<VA>();

                using RB = ECS::RigidBodyComponent;
                registerClass<RB>("RigidBody", "Rigid body state (solved by PhysicsSystem)")
                    .enumProperty("type", names({"static", "dynamic", "kinematic"}),
                                  [](RB &b) { return (int)b.type; }, [](RB &b, int v) { b.type = (ECS::BodyType)v; })
                    .property("mass", &RB::mass).range(0.001f, 1000.0f)
                    .property("restitution", &RB::restitution).range(0.0f, 1.0f)
                    .property("friction", &RB::friction).range(0.0f, 2.0f)
                    .property("linear_damping", &RB::linear_damping).range(0.0f, 5.0f)
                    .property("angular_damping", &RB::angular_damping).range(0.0f, 5.0f)
                    .property("gravity_scale", &RB::gravity_scale).range(-2.0f, 4.0f)
                    .property("use_gravity", &RB::use_gravity)
                    .property("linear_velocity", &RB::linear_velocity)
                    .property("angular_velocity", &RB::angular_velocity)
                    .property("allow_sleep", &RB::allow_sleep)
                    .property("active", &RB::active)
                    .property("sleeping", [](RB &b) { return b.sleeping; },
                              [](RB &b, bool v) { b.sleeping = v; if (!v) b.sleep_timer = 0.0f; })
                    .readonly("sleep_timer", [](RB &b) { return b.sleep_timer; });
                bindComponent<RB>();

                using Col = ECS::ColliderComponent;
                registerClass<Col>("Collider", "Collision shape used by the physics solver")
                    .enumProperty("shape", names({"sphere", "box", "plane", "capsule"}),
                                  [](Col &c) { return (int)c.shape; }, [](Col &c, int v) { c.shape = (ECS::ColliderShape)v; })
                    .property("half_extents", &Col::half_extents)
                    .property("radius", &Col::radius).range(0.001f, 100.0f)
                    .property("height", &Col::height).range(0.001f, 100.0f)
                    .property("center", &Col::center)
                    .property("is_trigger", &Col::is_trigger)
                    .property("debug_draw", &Col::debug_draw)
                    .property("collision_group", &Col::collision_group)
                    .property("collision_mask", &Col::collision_mask);
                bindComponent<Col>();

                using HJ = ECS::HingeJointComponent;
                registerClass<HJ>("HingeJoint", "Hinge constraint: point anchor + single rotation axis")
                    .property("other", [](HJ &j) { return (int64_t)j.other; },
                              [](HJ &j, int64_t v) { j.other = (ECS::EntityId)v; },
                              "entity id of the second body (-1 = world)")
                    .property("anchor", &HJ::anchor, "world-space anchor point")
                    .property("axis", &HJ::axis, "world-space rotation axis")
                    .property("enable_limit", &HJ::enable_limit)
                    .property("min_angle", &HJ::min_angle_degrees).range(-360.0f, 360.0f)
                    .property("max_angle", &HJ::max_angle_degrees).range(-360.0f, 360.0f)
                    .property("enable_motor", &HJ::enable_motor)
                    .property("motor_speed", &HJ::motor_speed)
                    .property("motor_force", &HJ::motor_force)
                    .readonly("current_angle", [](HJ &j) { return j.current_angle; });
                bindComponent<HJ>();

                using BJ = ECS::BallJointComponent;
                registerClass<BJ>("BallJoint", "Body-local ball socket with cone/twist limits")
                    .property("other", [](BJ &j) { return (int64_t)j.other; }, [](BJ &j, int64_t v) { j.other = (ECS::EntityId)v; })
                    .property("local_anchor_a", &BJ::local_anchor_a)
                    .property("local_anchor_b", &BJ::local_anchor_b)
                    .property("swing_limit", &BJ::swing_limit_degrees).range(0.0f, 179.0f)
                    .property("twist_limit", &BJ::twist_limit_degrees).range(0.0f, 179.0f)
                    .property("enable_limits", &BJ::enable_limits);
                bindComponent<BJ>();

                using AP = ECS::AnimationPlayerComponent;
                registerClass<AP>("AnimationPlayer", "Keyframe clip playback, crossfades, events and root motion")
                    .property("enabled", &AP::enabled)
                    .property("initial_clip", &AP::initial_clip)
                    .property("apply_root_motion", &AP::apply_root_motion)
                    .property("current_clip", [](AP &p) { return p.player.currentClip(); }, [](AP &p, const std::string &name) { p.player.play(name); })
                    .property("time", [](AP &p) { return p.player.currentTime(); }, [](AP &p, float time) { p.player.seek(time); })
                    .property("speed", [](AP &p) { return p.player.speed(); }, [](AP &p, float speed) { p.player.setSpeed(speed); })
                    .readonly("playing", [](AP &p) { return p.player.isPlaying(); })
                    .readonly("last_event", [](AP &p) { return p.fired_events.empty() ? std::string() : p.fired_events.back().name; })
                    .method("hasEvent", [](AP &p, const std::string &name) {
                        for (const auto &ev : p.fired_events)
                            if (ev.name == name) return true;
                        return false;
                    })
                    .method("pause", [](AP &p) { p.player.pause(true); })
                    .method("resume", [](AP &p) { p.player.resume(); })
                    .method("stop", [](AP &p) { p.player.stop(); })
                    .method("crossFade", [](AP &p, const std::string &name, float seconds) { return p.player.crossFade(name, seconds); });
                bindComponent<AP>();

                using AT = ECS::AnimationTreeComponent;
                registerClass<AT>("AnimationTree", "Clip/Blend2/Add2/BlendSpace1D/BlendSpace2D/state-machine animation graph")
                    .property("enabled", &AT::enabled)
                    .property("active", [](AT &t) { return t.tree.active; }, [](AT &t, bool active) { t.tree.active = active; })
                    .property("graph", [](AT &t) { return t.tree.graph_asset; }, [](AT &t, const std::string &path) { t.tree.graph_asset = path; })
                    .property("initial_state", [](AT &t) { return t.tree.initial_state; }, [](AT &t, const std::string &st) { t.tree.initial_state = st; })
                    .readonly("current_state", [](AT &t) {
                        auto *sm = Animation::findStateMachine(t.tree.root);
                        return sm ? sm->currentState() : std::string();
                    })
                    .readonly("previous_state", [](AT &t) {
                        auto *sm = Animation::findStateMachine(t.tree.root);
                        return sm ? sm->previousState() : std::string();
                    })
                    .readonly("transitioning", [](AT &t) {
                        auto *sm = Animation::findStateMachine(t.tree.root);
                        return sm ? sm->transitioning() : false;
                    })
                    .readonly("transition_weight", [](AT &t) {
                        auto *sm = Animation::findStateMachine(t.tree.root);
                        return sm ? sm->transitionWeight() : 1.0f;
                    })
                    .method("travel", [](AT &t, const std::string &target) {
                        auto *sm = Animation::findStateMachine(t.tree.root);
                        return sm ? sm->travel(target) : false;
                    })
                    .method("start", [](AT &t, const std::string &state) {
                        auto *sm = Animation::findStateMachine(t.tree.root);
                        return (sm && t.tree.library()) ? sm->start(state, *t.tree.library()) : false;
                    })
                    .method("setFloat", [](AT &t, const std::string &name, float value) {
                        t.tree.setParameter(name, value);
                        if (auto *sm = Animation::findStateMachine(t.tree.root)) sm->setFloat(name, value);
                    })
                    .method("getFloat", [](AT &t, const std::string &name) {
                        return t.tree.getParameter(name, 0.0f);
                    })
                    .method("setBool", [](AT &t, const std::string &name, bool value) {
                        t.tree.setBool(name, value);
                        if (auto *sm = Animation::findStateMachine(t.tree.root)) sm->setCondition(name, value);
                    })
                    .method("getBool", [](AT &t, const std::string &name) {
                        return t.tree.getBool(name, false);
                    })
                    .method("trigger", [](AT &t, const std::string &name) {
                        t.tree.trigger(name);
                        if (auto *sm = Animation::findStateMachine(t.tree.root)) sm->trigger(name);
                    });
                bindComponent<AT>();

                using NM = ECS::NavMeshVolumeComponent;
                registerClass<NM>("NavMesh", "2.5D navigation mesh volume and bake settings")
                    .property("enabled", &NM::enabled)
                    .property("auto_bake", &NM::auto_bake)
                    .property("debug_draw", &NM::debug_draw)
                    .property("cell_size", [](NM &m) { return m.settings.cell_size; }, [](NM &m, float v) { m.settings.cell_size = std::clamp(v, 0.1f, 4.0f); m.dirty = true; })
                    .property("agent_radius", [](NM &m) { return m.settings.agent_radius; }, [](NM &m, float v) { m.settings.agent_radius = std::clamp(v, 0.05f, 4.0f); m.dirty = true; })
                    .property("max_slope_degrees", [](NM &m) { return m.settings.max_slope_degrees; }, [](NM &m, float v) { m.settings.max_slope_degrees = std::clamp(v, 5.0f, 85.0f); m.dirty = true; })
                    .readonly("walkable_cells", [](NM &m) { return m.nav_mesh ? (int64_t)m.nav_mesh->stats().walkable_cells : (int64_t)0; })
                    .method("markDirty", [](NM &m) { m.dirty = true; });
                bindComponent<NM>();

                using NO = ECS::NavObstacleComponent;
                registerClass<NO>("NavObstacle", "Dynamic NavMesh obstacle carver or traversal penalty zone")
                    .property("enabled", &NO::enabled)
                    .property("carve", &NO::carve)
                    .property("half_extents", &NO::half_extents)
                    .property("radius", &NO::radius)
                    .property("height", &NO::height)
                    .property("area_cost", &NO::area_cost);
                bindComponent<NO>();

                using NA = ECS::NavAgentComponent;
                registerClass<NA>("NavAgent", "A* pathfinding agent with local crowd avoidance and animation speed sync")
                    .property("enabled", &NA::enabled)
                    .property("max_speed", &NA::max_speed)
                    .property("acceleration", &NA::acceleration)
                    .property("angular_speed", &NA::angular_speed)
                    .property("stopping_distance", &NA::stopping_distance)
                    .property("avoidance_enabled", &NA::avoidance_enabled)
                    .property("avoidance_radius", &NA::avoidance_radius)
                    .property("sync_animation_speed", &NA::sync_animation_speed)
                    .property("debug_draw", &NA::debug_draw)
                    .readonly("arrived", [](NA &a) { return a.arrived; })
                    .readonly("remaining_distance", [](NA &a) { return a.remaining_distance; })
                    .readonly("velocity", [](NA &a) { return a.velocity; })
                    .method("setTarget", [](NA &a, Math::Vec3 p) { a.target = p; a.has_target = true; a.arrived = false; a.repath_requested = true; a.path_status = ECS::NavPathStatus::Moving; })
                    .method("stop", [](NA &a) { a.has_target = false; a.path.clear(); a.velocity = Math::Vec3(0.0f); a.path_status = ECS::NavPathStatus::Idle; });
                bindComponent<NA>();

                using BT = ECS::BehaviorTreeComponent;
                registerClass<BT>("BehaviorTree", "Hierarchical AI behavior tree with typed blackboard")
                    .property("enabled", &BT::enabled)
                    .property("active", &BT::active)
                    .property("tick_interval", &BT::tick_interval)
                    .property("tree", &BT::tree_asset)
                    .readonly("active_node", [](BT &b) { return b.active_node_name; })
                    .readonly("status", [](BT &b) { return std::string(Navigation::btStatusName(b.last_status)); })
                    .method("reset", [](BT &b) { b.tree.reset(); b.last_status = Navigation::BTStatus::Idle; b.active_node_name.clear(); });
                bindComponent<BT>();

                using SK = ECS::SkeletonComponent;
                registerClass<SK>("Skeleton", "Runtime poses, GPU skinning, two-bone IK and distance LOD")
                    .property("gpu_skinning", &SK::gpu_skinning)
                    .property("animation_lod", &SK::animation_lod)
                    .property("lod_near", &SK::lod_near)
                    .property("lod_far", &SK::lod_far)
                    .property("ik_enabled", [](SK &s) { return s.ik.enabled; }, [](SK &s, bool v) { s.ik.enabled = v; })
                    .property("ik_tip", [](SK &s) { return s.ik.tip; }, [](SK &s, int v) { s.ik.tip = v; })
                    .property("ik_target", [](SK &s) { return s.ik.target; }, [](SK &s, Math::Vec3 v) { s.ik.target = v; })
                    .property("ik_pole", [](SK &s) { return s.ik.pole; }, [](SK &s, Math::Vec3 v) { s.ik.pole = v; })
                    .property("ik_weight", [](SK &s) { return s.ik.weight; }, [](SK &s, float v) { s.ik.weight = Math::saturate(v); })
                    .readonly("ik_solved", [](SK &s) { return s.ik_solved; })
                    .readonly("lod_stride", [](SK &s) { return s.lod_stride; })
                    .readonly("sampled_frames", [](SK &s) { return s.sampled_frames; })
                    .readonly("held_frames", [](SK &s) { return s.held_frames; })
                    .property("show_bones", &SK::show_bones)
                    .property("show_bounds", &SK::show_bounds)
                    .readonly("joint_count", [](SK &s) { return (int64_t)s.local_poses.size(); })
                    .readonly("pose_revision", [](SK &s) { return s.pose_revision; });
                bindComponent<SK>();

                using RD = ECS::RagdollComponent;
                registerClass<RD>("Ragdoll", "Physical bone bodies and animation recovery")
                    .property("active", &RD::active)
                    .property("root_node", &RD::root_node)
                    .property("swing_limit", &RD::swing_limit_degrees).range(0.0f, 179.0f)
                    .property("twist_limit", &RD::twist_limit_degrees).range(0.0f, 179.0f)
                    .property("recovery_duration", &RD::recovery_duration).range(0.0f, 5.0f)
                    .readonly("initialized", [](RD &r) { return r.initialized; });
                bindComponent<RD>();

                using PE = ECS::ParticleEmitterComponent;
                registerClass<PE>("Particles", "3D particle emitter with deterministic emission and optional GPU simulation")
                    .property("enabled", &PE::enabled)
                    .property("emitting", &PE::emitting)
                    .property("gpu_simulation", &PE::gpu_simulation)
                    .readonly("gpu_active", [](PE &p) { return p.gpu.id != 0 && !p.gpu_failed; })
                    .property("capacity", &PE::capacity)
                    .property("emission_rate", &PE::emission_rate).range(0.0f, 131072.0f)
                    .property("lifetime_min", &PE::lifetime_min).range(0.001f, 60.0f)
                    .property("lifetime_max", &PE::lifetime_max).range(0.001f, 60.0f)
                    .property("speed_min", &PE::speed_min).range(0.0f, 100.0f)
                    .property("speed_max", &PE::speed_max).range(0.0f, 100.0f)
                    .property("direction", &PE::direction)
                    .property("spread", &PE::spread).range(0.0f, 180.0f)
                    .property("gravity", &PE::gravity)
                    .property("damping", &PE::damping).range(0.0f, 20.0f)
                    .property("turbulence", &PE::turbulence).range(0.0f, 20.0f)
                    .property("turbulence_frequency", &PE::turbulence_frequency).range(0.01f, 20.0f)
                    .property("radial_acceleration", &PE::radial_acceleration).range(-50.0f, 50.0f)
                    .property("vortex_strength", &PE::vortex_strength).range(-50.0f, 50.0f)
                    .property("angular_velocity", &PE::angular_velocity).range(-30.0f, 30.0f)
                    .enumProperty("shape", names({"point", "sphere", "sphere_surface", "box", "cone", "ring"}),
                                  [](PE &p) { return (int)p.shape; },
                                  [](PE &p, int v) { p.shape = (ECS::EmissionShape)v; })
                    .property("shape_extents", &PE::shape_extents)
                    .property("shape_radius", &PE::shape_radius).range(0.0f, 100.0f)
                    .property("shape_angle", &PE::shape_angle).range(0.0f, 179.0f)
                    .property("local_coords", &PE::local_coords)
                    .property("one_shot", &PE::one_shot)
                    .property("prewarm", &PE::prewarm).range(0.0f, 30.0f)
                    .property("start_delay", &PE::start_delay).range(0.0f, 30.0f)
                    .property("duration", &PE::duration).range(0.0f, 120.0f)
                    .property("looping", &PE::looping)
                    .property("seed", &PE::seed)
                    .property("base_size", &PE::base_size).range(0.0f, 20.0f)
                    .property("texture", &PE::texture)
                    .enumProperty("blend_mode", names({"alpha", "additive"}),
                                  [](PE &p) { return (int)p.blend_mode; },
                                  [](PE &p, int v) {
                                      p.blend_mode = (ECS::BlendMode)v;
                                      p.additive = (p.blend_mode == ECS::BlendMode::Additive);
                                  })
                    .property("additive", &PE::additive)
                    .property("mesh_source", &PE::mesh_source)
                    .property("soft_distance", &PE::soft_distance).range(0.f, 100.f)
                    .enumProperty("render_mode", names({"billboard", "stretched", "horizontal", "vertical", "mesh"}),
                                  [](PE &p) { return (int)p.render_mode; },
                                  [](PE &p, int v) { p.render_mode = (ECS::ParticleRenderMode)v; })
                    .property("velocity_stretch", &PE::velocity_stretch).range(0.0f, 2.0f)
                    .property("length_scale", &PE::length_scale).range(0.1f, 20.0f)
                    .property("sheet_columns", &PE::sheet_columns)
                    .property("sheet_rows", &PE::sheet_rows)
                    .property("sheet_fps", &PE::sheet_fps).range(0.0f, 120.0f)
                    .property("sheet_random_start", &PE::sheet_random_start)
                    .property("trail_enabled", &PE::trail_enabled)
                    .property("trail_segments", &PE::trail_segments)
                    .property("trail_lifetime", &PE::trail_lifetime).range(0.01f, 10.0f)
                    .property("trail_width_scale", &PE::trail_width_scale).range(0.01f, 4.0f)
                    .property("collision_enabled", &PE::collision_enabled)
                    .property("collision_radius", &PE::collision_radius).range(0.0f, 5.0f)
                    .property("bounce", &PE::bounce).range(0.0f, 1.0f)
                    .property("friction", &PE::friction).range(0.0f, 1.0f)
                    .property("kill_on_collision", &PE::kill_on_collision)
                    .property("vfx_asset", &PE::vfx_asset)
                    .readonly("alive", [](PE &p) { return (int64_t)p.alive_count; })
                    .readonly("emitted", [](PE &p) { return p.emitted; })
                    .readonly("sub_emitted", [](PE &p) { return p.sub_emitted; })
                    .readonly("expired", [](PE &p) { return p.expired; })
                    .readonly("dropped", [](PE &p) { return p.dropped; })
                    .readonly("collisions", [](PE &p) { return p.collisions; });
                bindComponent<PE>();

                using TR = ECS::TrailRendererComponent;
                registerClass<TR>("TrailRenderer", "World-space 3D ribbon trail renderer")
                    .property("enabled", &TR::enabled)
                    .property("emitting", &TR::emitting)
                    .property("lifetime", &TR::lifetime).range(0.01f, 30.0f)
                    .property("min_vertex_distance", &TR::min_vertex_distance).range(0.001f, 10.0f)
                    .property("max_points", &TR::max_points)
                    .property("width_start", &TR::width_start).range(0.0f, 20.0f)
                    .property("width_end", &TR::width_end).range(0.0f, 20.0f)
                    .property("texture", &TR::texture)
                    .enumProperty("blend_mode", names({"alpha", "additive"}),
                                  [](TR &t) { return (int)t.blend_mode; },
                                  [](TR &t, int v) { t.blend_mode = (ECS::BlendMode)v; })
                    .enumProperty("alignment", names({"view", "world_up", "local_y"}),
                                  [](TR &t) { return (int)t.alignment; },
                                  [](TR &t, int v) { t.alignment = (ECS::TrailAlignment)v; })
                    .enumProperty("uv_mode", names({"stretch", "tile"}),
                                  [](TR &t) { return (int)t.uv_mode; },
                                  [](TR &t, int v) { t.uv_mode = (ECS::TrailUVMode)v; })
                    .property("tile_length", &TR::tile_length).range(0.01f, 50.0f)
                    .property("local_coords", &TR::local_coords)
                    .readonly("point_count", [](TR &t) { return (int64_t)t.points.size(); });
                bindComponent<TR>();

                using AL2 = ECS::AudioListener2DComponent;
                registerClass<AL2>("AudioListener2D", "2D spatial audio listener")
                    .property("current", &AL2::current)
                    .property("pan_range", &AL2::pan_range).range(1.0f, 4096.0f);
                bindComponent<AL2>();

                using AL3 = ECS::AudioListener3DComponent;
                registerClass<AL3>("AudioListener3D", "3D spatial audio listener")
                    .property("current", &AL3::current)
                    .enumProperty("doppler_tracking", names({"disabled", "idle", "physics"}),
                                  [](AL3 &l) { return (int)l.doppler_tracking; },
                                  [](AL3 &l, int v) { l.doppler_tracking = (Audio::DopplerTracking)v; });
                bindComponent<AL3>();

                using ASP = ECS::AudioStreamPlayerComponent;
                registerAudioPlayer<ASP>("AudioStreamPlayer", "Global non-positional audio stream player")
                    .property("pan", &ASP::pan).range(-1.0f, 1.0f);
                bindComponent<ASP>();

                using ASP2 = ECS::AudioStreamPlayer2DComponent;
                registerAudioPlayer<ASP2>("AudioStreamPlayer2D", "2D positional audio stream player")
                    .property("max_distance", &ASP2::max_distance).range(10.0f, 5000.0f)
                    .property("attenuation", &ASP2::attenuation).range(0.1f, 8.0f)
                    .property("panning_strength", &ASP2::panning_strength).range(0.0f, 3.0f);
                bindComponent<ASP2>();

                using ASP3 = ECS::AudioStreamPlayer3DComponent;
                registerAudioPlayer<ASP3>("AudioStreamPlayer3D", "3D spatial + Doppler audio stream player")
                    .enumProperty("attenuation_model", names({"inverse", "inverse_square", "logarithmic", "disabled"}),
                                  [](ASP3 &p) { return (int)p.attenuation_model; },
                                  [](ASP3 &p, int v) { p.attenuation_model = (Audio::AttenuationModel)v; })
                    .property("unit_size", &ASP3::unit_size).range(0.1f, 100.0f)
                    .property("max_db", &ASP3::max_db).range(-24.0f, 12.0f)
                    .property("max_distance", &ASP3::max_distance).range(0.0f, 500.0f)
                    .property("panning_strength", &ASP3::panning_strength).range(0.0f, 3.0f)
                    .property("emission_angle_enabled", &ASP3::emission_angle_enabled)
                    .property("emission_angle_degrees", &ASP3::emission_angle_degrees).range(5.0f, 180.0f)
                    .enumProperty("doppler_tracking", names({"disabled", "idle", "physics"}),
                                  [](ASP3 &p) { return (int)p.doppler_tracking; },
                                  [](ASP3 &p, int v) { p.doppler_tracking = (Audio::DopplerTracking)v; })
                    .property("doppler_scale", &ASP3::doppler_scale).range(0.0f, 4.0f)
                    .property("occlusion_enabled", &ASP3::occlusion_enabled)
                    .property("occlusion_damp_db", &ASP3::occlusion_damp_db).range(-48.0f, 0.0f)
                    .property("occlusion_cutoff_hz", &ASP3::occlusion_cutoff_hz).range(150.0f, 18000.0f)
                    .property("occlusion_smoothing", &ASP3::occlusion_smoothing).range(0.0f, 2.0f)
                    .property("reverb_send_scale", &ASP3::reverb_send_scale).range(0.0f, 2.0f)
                    .property("debug_draw", &ASP3::debug_draw)
                    .readonly("current_occlusion", [](ASP3 &p) { return p.current_occlusion; })
                    .readonly("current_distance", [](ASP3 &p) { return p.current_distance; })
                    .readonly("current_reverb_send", [](ASP3 &p) { return p.current_reverb_send; })
                    .readonly("active_reverb_bus", [](ASP3 &p) { return p.active_reverb_bus; });
                bindComponent<ASP3>();

                using MS = ECS::MultiplayerSyncComponent;
                registerClass<MS>("MultiplayerSync", "Replicate local position, rotation and a gameplay integer from host")
                    .property("network_id", &MS::network_id).range(1, 65535)
                    .property("smooth_ms", &MS::smooth_ms).range(0.f, 500.f)
                    .property("state", &MS::state);
                bindComponent<MS>();

                using ARZ = ECS::AudioReverbZoneComponent;
                registerClass<ARZ>("AudioReverbZone", "3D spatial reverb zone with smooth boundary blend")
                    .property("enabled", &ARZ::enabled)
                    .enumProperty("shape", names({"sphere", "box"}),
                                  [](ARZ &z) { return (int)z.shape; },
                                  [](ARZ &z, int v) { z.shape = (Audio::ReverbZoneShape)v; })
                    .property("radius", &ARZ::radius).range(0.1f, 200.0f)
                    .property("half_extents", &ARZ::half_extents)
                    .property("blend_distance", &ARZ::blend_distance).range(0.0f, 100.0f)
                    .property("reverb_bus", &ARZ::reverb_bus)
                    .property("send_level", &ARZ::send_level).range(0.0f, 1.5f)
                    .property("override_bus_reverb", &ARZ::override_bus_reverb)
                    .property("room_size", &ARZ::room_size).range(0.0f, 1.0f)
                    .property("damping", &ARZ::damping).range(0.0f, 1.0f)
                    .property("wet", &ARZ::wet).range(0.0f, 1.0f)
                    .property("spread", &ARZ::spread).range(0.0f, 1.0f)
                    .property("priority", &ARZ::priority)
                    .property("debug_draw", &ARZ::debug_draw)
                    .readonly("current_weight", [](ARZ &z) { return z.current_weight; });
                bindComponent<ARZ>();

                using AR = ECS::AudioReactiveComponent;
                registerClass<AR>("AudioReactive", "Bus spectrum & beat-sequence reactive driver")
                    .property("enabled", &AR::enabled)
                    .property("bus", &AR::bus)
                    .enumProperty("band", names({"full", "sub_bass", "bass", "low_mid", "mid", "high_mid", "treble"}),
                                  [](AR &r) { return (int)r.band; },
                                  [](AR &r, int v) { r.band = (Audio::ReactiveBand)v; })
                    .property("gain", &AR::gain).range(0.0f, 5.0f)
                    .property("smoothing", &AR::smoothing).range(0.0f, 0.95f)
                    .property("drive_particles", &AR::drive_particles)
                    .property("base_emission_rate", &AR::base_emission_rate).range(0.0f, 1000.0f)
                    .property("reactive_emission_rate", &AR::reactive_emission_rate).range(0.0f, 2000.0f)
                    .property("burst_on_beat", &AR::burst_on_beat)
                    .property("beat_burst_count", &AR::beat_burst_count)
                    .readonly("level", [](AR &r) { return r.current_level; })
                    .readonly("beat_bursts", [](AR &r) { return (int64_t)r.total_beat_bursts; });
                bindComponent<AR>();
            }

            template <typename Tracker>
            Value trackerLandmark(const Tracker &tracker, const Value &index)
            {
                // Validate before narrowing: a missing argument must not turn into index 0.
                if (!index.isNumber()) return {};
                const double i = index.asFloat();
                if (!(i >= 0 && i < tracker.landmarks.size() && i == std::floor(i))) return {};
                return tracker.landmarks[static_cast<size_t>(i)];
            }

            void registerVision()
            {
                using Capture = ECS::CameraCaptureComponent;
                registerClass<Capture>(Capture::kComponentName, "Camera capture request and host-reported status")
                    .property("enabled", &Capture::enabled, "Requests capture; the host controls device access")
                    .property("device", &Capture::device)
                    .property("width", &Capture::width)
                    .property("height", &Capture::height)
                    .property("fps", &Capture::fps)
                    .property("inference_fps", &Capture::inference_fps)
                    .property("mirror", &Capture::mirror)
                    .property("background", &Capture::background)
                    .readonly("tree_visible", [](const Capture &c) { return c.tree_visible; })
                    .readonly("live", [](const Capture &c) { return c.live; })
                    .readonly("status", [](const Capture &c) { return c.status; })
                    .readonly("frame_id", [](const Capture &c) { return c.frame_id; })
                    .readonly("frame_width", [](const Capture &c) { return c.frame_width; })
                    .readonly("frame_height", [](const Capture &c) { return c.frame_height; });
                bindComponent<Capture>();

                using Face = ECS::FaceTrackerComponent;
                registerClass<Face>(Face::kComponentName, "Face landmarks, expressions and blendshape coefficients")
                    .property("enabled", &Face::enabled)
                    .property("source", &Face::source)
                    .property("pucker_threshold", &Face::pucker_threshold).range(0.0f, 1.0f)
                    .readonly("tracked", [](const Face &f) { return f.tracked; })
                    .readonly("puckering", [](const Face &f) { return f.puckering; })
                    .readonly("mouth_open", [](const Face &f) { return f.mouth_open; })
                    .readonly("blink", [](const Face &f) { return f.blink; })
                    .readonly("confidence", [](const Face &f) { return f.confidence; })
                    .readonly("pucker", [](const Face &f) { return f.pucker; })
                    .readonly("funnel", [](const Face &f) { return f.funnel; })
                    .readonly("jaw_open", [](const Face &f) { return f.jaw_open; })
                    .readonly("smile", [](const Face &f) { return f.smile; })
                    .readonly("mouth_position", [](const Face &f) { return f.mouth_position; })
                    .readonly("face_direction", [](const Face &f) { return f.face_direction; })
                    .readonly("landmarks", [](const Face &f) -> const auto & { return f.landmarks; })
                    .readonly("blendshapes", [](const Face &f) -> const auto & { return f.blendshapes; })
                    .readonly("frame_id", [](const Face &f) { return f.frame_id; })
                    .method("blendshape", [](const Face &f, const std::string &name) -> Value
                            {
                                for (int i = 0; i < Vision::kBlendshapeCount && static_cast<size_t>(i) < f.blendshapes.size(); ++i)
                                    if (name == Vision::blendshapeName(i)) return f.blendshapes[i];
                                return {};
                            }, "Returns the coefficient by name (e.g. mouthPucker), or nil if unavailable")
                    .method("landmark", trackerLandmark<Face>, "Returns a vec3 by zero-based index, or nil if unavailable");
                bindComponent<Face>();

                using Hand = ECS::HandTrackerComponent;
                registerClass<Hand>(Hand::kComponentName, "Hand landmarks, gestures and motion")
                    .property("enabled", &Hand::enabled)
                    .property("source", &Hand::source)
                    .property("hand_index", &Hand::hand_index)
                    .readonly("tracked", [](const Hand &h) { return h.tracked; })
                    .readonly("confidence", [](const Hand &h) { return h.confidence; })
                    .readonly("pinch", [](const Hand &h) { return h.pinch; })
                    .readonly("openness", [](const Hand &h) { return h.openness; })
                    .readonly("gesture", [](const Hand &h) { return h.gesture; })
                    .readonly("handedness", [](const Hand &h) { return h.handedness; })
                    .readonly("index_tip", [](const Hand &h) { return h.index_tip; })
                    .readonly("velocity", [](const Hand &h) { return h.velocity; })
                    .readonly("landmarks", [](const Hand &h) -> const auto & { return h.landmarks; })
                    .readonly("frame_id", [](const Hand &h) { return h.frame_id; })
                    .method("landmark", trackerLandmark<Hand>, "Returns a vec3 by zero-based index, or nil if unavailable");
                bindComponent<Hand>();
            }

            void registerRendering()
            {
                using Mat = Render::Material;
                registerClass<Mat>("Material", "Editable surface: PBR parameters, textures and render state")
                    .property("name", &Mat::name)
                    .readonly("index", [](Mat &m) { return (int64_t)m.index; })
                    .property("base_color", [](Mat &m) { return m.base_color; }, [](Mat &m, Math::Color c) { m.base_color = c; m.touch(); })
                    .property("metallic", [](Mat &m) { return m.metallic; }, [](Mat &m, float v) { m.metallic = v; m.touch(); }).range(0.0f, 1.0f)
                    .property("roughness", [](Mat &m) { return m.roughness; }, [](Mat &m, float v) { m.roughness = v; m.touch(); }).range(0.0f, 1.0f)
                    .property("emissive", [](Mat &m) { return m.emissive; }, [](Mat &m, Math::Color c) { m.emissive = c; m.touch(); })
                    .property("emissive_strength", [](Mat &m) { return m.emissive_strength; },
                              [](Mat &m, float v) { m.emissive_strength = v; m.touch(); }).range(0.0f, 50.0f)
                    .property("normal_scale", [](Mat &m) { return m.normal_scale; }, [](Mat &m, float v) { m.normal_scale = v; m.touch(); }).range(0.0f, 2.0f)
                    .property("occlusion_strength", [](Mat &m) { return m.occlusion_strength; },
                              [](Mat &m, float v) { m.occlusion_strength = v; m.touch(); }).range(0.0f, 1.0f)
                    .property("alpha_cutoff", [](Mat &m) { return m.alpha_cutoff; }, [](Mat &m, float v) { m.alpha_cutoff = v; m.touch(); }).range(0.0f, 1.0f)
                    .property("subsurface", [](Mat &m) { return m.subsurface; }, [](Mat &m, float v) { m.subsurface = v; m.touch(); }).range(0.0f, 1.0f)
                    .property("subsurface_color", [](Mat &m) { return m.subsurface_color; }, [](Mat &m, Math::Color c) { m.subsurface_color = c; m.touch(); })
                    .property("clearcoat", [](Mat &m) { return m.clearcoat; }, [](Mat &m, float v) { m.clearcoat = v; m.touch(); }).range(0.0f, 1.0f)
                    .property("clearcoat_roughness", [](Mat &m) { return m.clearcoat_roughness; }, [](Mat &m, float v) { m.clearcoat_roughness = v; m.touch(); }).range(0.0f, 1.0f)
                    .property("fx_layer", [](Mat &m) { return m.fx.layer; }, [](Mat &m, bool v) { m.fx.layer = v; m.touch(); })
                    .property("fx_loop", [](Mat &m) { return m.fx.loop; }, [](Mat &m, bool v) { m.fx.loop = v; m.touch(); })
                    .property("fx_strength", [](Mat &m) { return m.fx.strength; },
                              [](Mat &m, float v) { m.fx.strength = std::clamp(v, 0.f, 1.f); m.touch(); }).range(0.f, 1.f)
                    .property("fx_duration", [](Mat &m) { return m.fx.duration; },
                              [](Mat &m, float v) { m.fx.duration = std::clamp(v, 0.01f, 30.f); m.touch(); }).range(0.01f, 30.f)
                    .property("distortion", [](Mat &m) { return m.fx.distortion; },
                              [](Mat &m, float v) { m.fx.distortion = std::clamp(v, 0.f, 0.25f); m.touch(); }).range(0.f, 0.25f)
                    .property("dissolve", [](Mat &m) { return m.fx.dissolve; },
                              [](Mat &m, float v) { m.fx.dissolve = std::clamp(v, 0.f, 1.f); m.touch(); }).range(0.f, 1.f)
                    .property("edge_width", [](Mat &m) { return m.fx.edge_width; },
                              [](Mat &m, float v) { m.fx.edge_width = std::clamp(v, 0.f, 0.5f); m.touch(); }).range(0.f, 0.5f)
                    .property("fresnel", [](Mat &m) { return m.fx.fresnel; },
                              [](Mat &m, float v) { m.fx.fresnel = std::clamp(v, 0.f, 16.f); m.touch(); }).range(0.f, 16.f)
                    .property("fresnel_power", [](Mat &m) { return m.fx.fresnel_power; },
                              [](Mat &m, float v) { m.fx.fresnel_power = std::clamp(v, 0.1f, 16.f); m.touch(); }).range(0.1f, 16.f)
                    .property("depth_fade", [](Mat &m) { return m.fx.depth_fade; },
                              [](Mat &m, float v) { m.fx.depth_fade = std::clamp(v, 0.f, 100.f); m.touch(); }).range(0.f, 100.f)
                    .property("noise_scale", [](Mat &m) { return m.fx.noise_scale; },
                              [](Mat &m, float v) { m.fx.noise_scale = std::clamp(v, 0.1f, 64.f); m.touch(); }).range(0.1f, 64.f)
                    .property("flow_speed", [](Mat &m) { return m.fx.flow_speed; },
                              [](Mat &m, float v) { m.fx.flow_speed = std::clamp(v, -8.f, 8.f); m.touch(); }).range(-8.f, 8.f)
                    .property("edge_color", [](Mat &m) { return m.fx.edge_color; },
                              [](Mat &m, Math::Color c) {
                                  m.fx.edge_color = {std::clamp(c.r, 0.f, 16.f), std::clamp(c.g, 0.f, 16.f),
                                                     std::clamp(c.b, 0.f, 16.f), 1.f};
                                  m.touch();
                              })
                    .property("transmission", [](Mat &m) { return m.transmission; }, [](Mat &m, float v) { m.transmission = v; m.touch(); }).range(0.0f, 1.0f)
                    .property("ior", [](Mat &m) { return m.ior; }, [](Mat &m, float v) { m.ior = v; m.touch(); }).range(1.0f, 3.0f)
                    .property("anisotropy", [](Mat &m) { return m.anisotropy; }, [](Mat &m, float v) { m.anisotropy = v; m.touch(); }).range(0.0f, 1.0f)
                    .property("anisotropy_rotation", [](Mat &m) { return m.anisotropy_rotation; }, [](Mat &m, float v) { m.anisotropy_rotation = v; m.touch(); }).range(-3.141593f, 3.141593f)
                    .property("transmission_thickness", [](Mat &m) { return m.transmission_thickness; }, [](Mat &m, float v) { m.transmission_thickness = v; m.touch(); }).range(0.0f, 10.0f)
                    .property("sheen", [](Mat &m) { return m.sheen; }, [](Mat &m, float v) { m.sheen = v; m.touch(); }).range(0.0f, 1.0f)
                    .property("sheen_roughness", [](Mat &m) { return m.sheen_roughness; }, [](Mat &m, float v) { m.sheen_roughness = v; m.touch(); }).range(0.04f, 1.0f)
                    .property("sheen_color", [](Mat &m) { return m.sheen_color; }, [](Mat &m, Math::Color c) { m.sheen_color = c; m.touch(); })
                    .property("thickness", [](Mat &m) { return m.thickness; }, [](Mat &m, float v) { m.thickness = v; m.touch(); }).range(0.05f, 4.0f)
                    .property("uv_scale", [](Mat &m) { return m.uv_scale; }, [](Mat &m, Math::Vec2 v) { m.uv_scale = v; m.touch(); })
                    .property("uv_offset", [](Mat &m) { return m.uv_offset; }, [](Mat &m, Math::Vec2 v) { m.uv_offset = v; m.touch(); })
                    .enumProperty("shading", names({"default", "cook_torrance", "blinn_phong", "unlit", "subsurface", "cloth", "surface_fx"}), [](Mat &m) { return (int)m.shading; },
                                  [](Mat &m, int v) { m.shading = (Render::MaterialShading)v; m.touch(); })
                    .enumProperty("blend", names({"opaque", "masked", "transparent", "additive"}), [](Mat &m) { return (int)m.blend; },
                                  [](Mat &m, int v) { m.blend = (Render::MaterialBlend)v; m.touch(); })
                    .enumProperty("cull", names({"back", "front", "none"}), [](Mat &m) { return (int)m.cull; },
                                  [](Mat &m, int v) { m.cull = (Render::MaterialCull)v; m.touch(); })
                    .property("double_sided", [](Mat &m) { return m.double_sided; }, [](Mat &m, bool v) { m.double_sided = v; m.touch(); })
                    .property("depth_test", [](Mat &m) { return m.depth_test; }, [](Mat &m, bool v) { m.depth_test = v; m.touch(); })
                    .property("depth_write", [](Mat &m) { return m.depth_write; }, [](Mat &m, bool v) { m.depth_write = v; m.touch(); })
                    .method("setTexture", [](Mat &m, Value slot, Value source)
                            {
                                Render::TextureSlot s;
                                if (!slotArg(slot, s)) return false;
                                if (auto rt = Traits<Render::RenderTexturePtr>::from(source))
                                {
                                    m.setRenderTexture(s, rt);
                                    return true;
                                }
                                return m.setTexture(s, source.isNil() ? std::string() : source.asString());
                            }, "slot: base_color | metallic_roughness | normal | occlusion | emissive; source: file path or RenderTexture")
                    .method("clearTexture", [](Mat &m, Value slot)
                            {
                                Render::TextureSlot s;
                                if (slotArg(slot, s)) m.clearTexture(s);
                            })
                    .method("enableTexture", [](Mat &m, Value slot, bool on)
                            {
                                Render::TextureSlot s;
                                if (slotArg(slot, s)) m.setTextureEnabled(s, on);
                            })
                    .method("texture", [](Mat &m, Value slot)
                            {
                                Render::TextureSlot s;
                                return slotArg(slot, s) ? m.textureSource(s) : std::string();
                            }, "source of the texture in `slot`")
                    .method("clone", [](Mat &m, Value name)
                            {
                                Render::RenderSystem *rs = renderer();
                                std::string n = name.isNil() ? m.name + "_copy" : name.asString();
                                return rs ? rs->scene().cloneMaterial(m, n) : nullptr;
                            }, "independent copy registered in the material library")
                    .constructor([](Value name)
                                 {
                                     Render::RenderSystem *rs = renderer();
                                     return rs ? rs->scene().createMaterial(name.isNil() ? "material" : name.asString()) : nullptr;
                                 }, "(string name)");

                using RT = Render::RenderTexture;
                registerClass<RT>("RenderTexture", "Offscreen colour (+depth) target, samplable by materials / blits / UI")
                    .readonly("name", [](RT &t) { return t.name(); })
                    .readonly("width", [](RT &t) { return (int64_t)t.width(); })
                    .readonly("height", [](RT &t) { return (int64_t)t.height(); })
                    .readonly("hdr", [](RT &t) { return t.hdr(); })
                    .readonly("has_depth", [](RT &t) { return t.hasDepth(); })
                    .method("resize", [](RT &t, int64_t w, int64_t h) { return t.resize((uint32_t)std::max<int64_t>(1, w), (uint32_t)std::max<int64_t>(1, h)); })
                    .constructor([](Value name, Value w, Value h, Value hdr, Value depth)
                                 {
                                     Render::RenderSystem *rs = renderer();
                                     if (!rs) return Render::RenderTexturePtr();
                                     return rs->createRenderTexture(name.isNil() ? "render_texture" : name.asString(),
                                                                    (uint32_t)std::max<int64_t>(1, w.isNil() ? 256 : w.asInt()),
                                                                    (uint32_t)std::max<int64_t>(1, h.isNil() ? 256 : h.asInt()),
                                                                    hdr.isNil() ? false : hdr.asBool(), depth.isNil() ? true : depth.asBool());
                                 }, "(string name, int width, int height, [bool hdr=false], [bool depth=true])");

                registerClass<MeshAsset>("MeshAsset", "GPU mesh (procedural or loaded model) usable by entities and command buffers")
                    .readonly("name", [](MeshAsset &m) { return m.name; })
                    .readonly("sub_meshes", [](MeshAsset &m) { return (int64_t)m.gpu_meshes.size(); })
                    .readonly("bounds_min", [](MeshAsset &m) { return m.model ? m.model->bounds.minPoint : Math::Vec3(0.0f); })
                    .readonly("bounds_max", [](MeshAsset &m) { return m.model ? m.model->bounds.maxPoint : Math::Vec3(0.0f); })
                    .method("material", [](MeshAsset &m, Value sub)
                            {
                                Render::RenderSystem *rs = renderer();
                                size_t i = sub.isNil() ? 0 : (size_t)sub.asInt();
                                if (!rs || i >= m.gpu_meshes.size()) return Render::MaterialPtr();
                                Render::GpuMesh *gm = rs->scene().mesh(m.gpu_meshes[i]);
                                return gm ? rs->scene().materialPtr(gm->material_index) : nullptr;
                            }, "the material imported / created with sub mesh `i`");

                using CB = Render::CommandBuffer;
                registerClass<CB>("CommandBuffer", "Recorded rendering commands (organise now, execute on the GPU later)")
                    .property("name", [](CB &c) { return c.name(); }, [](CB &c, std::string n) { c.setName(n); })
                    .readonly("count", [](CB &c) { return (int64_t)c.size(); })
                    .method("clear", [](CB &c) { c.clear(); }, "removes every recorded command")
                    .method("setRenderTarget", [](CB &c, Value target) { c.setRenderTarget(targetFromValue(target)); },
                            "RenderTexture | \"camera\" | \"backbuffer\"")
                    .method("clearRenderTarget", [](CB &c, Value color, Value depth)
                            {
                                c.clearRenderTarget(!color.isNil() && !(color.type() == ValueType::Bool && !color.asBool()),
                                                    colorArg(color, Math::Color(0, 0, 0, 1)), depth.isNil() ? true : depth.asBool());
                            }, "(color or false, [bool depth=true])")
                    .method("setViewport", [](CB &c, float x, float y, float w, float h) { c.setViewport(x, y, w, h); }, "pixels, top-left origin")
                    .method("resetViewport", [](CB &c) { c.resetViewport(); })
                    .method("setCamera", [](CB &c, Math::Vec3 eye, Math::Vec3 target, Value fov, Value n, Value f)
                            { c.setCamera(eye, target, floatArg(fov, 60.0f), floatArg(n, 0.05f), floatArg(f, 500.0f)); },
                            "(vec3 eye, vec3 target, [fov=60], [near], [far])")
                    .method("setViewProjection", [](CB &c, Math::Mat4 v, Math::Mat4 p) { c.setViewProjection(v, p); })
                    .method("setCameraEntity", [](CB &c, ECS::Entity e) { c.setCameraEntity(e); })
                    .method("resetCamera", [](CB &c) { c.resetCamera(); })
                    .method("setDepthTest", [](CB &c, bool on) { c.setDepthTest3D(on); }, "depth test of 3D primitives / text")
                    .method("drawMesh", [](CB &c, MeshAssetPtr mesh, Value transform, std::shared_ptr<Render::Material> material)
                            {
                                if (!mesh) return;
                                Math::Mat4 m = transformArg(transform);
                                for (uint32_t gm : mesh->gpu_meshes) c.drawMesh(gm, m, material);
                            }, "(MeshAsset, mat4 or vec3 position, [Material])")
                    .method("drawEntity", [](CB &c, ECS::Entity e) { c.drawEntity(e); })
                    .method("drawScene", [](CB &c) { c.drawScene(); }, "every visible mesh entity, culled for the current camera")
                    .method("drawSkybox", [](CB &c) { c.drawSkybox(); })
                    .method("blit", [](CB &c, Value src, Value dst, Value effect, Value params, Value tint)
                            {
                                c.blit(targetFromValue(src), targetFromValue(dst), effectArg(effect),
                                       params.isNil() ? Math::Vec4(1.0f, 2.0f, 0.0f, 0.0f) : params.asVec4(),
                                       colorArg(tint, Math::Color::white()));
                            }, "(src, dst, [effect name], [vec4 params: strength, radius, ...], [tint color])")
                    .method("drawRect", [](CB &c, float x, float y, float w, float h, Value color)
                            { c.drawRect(x, y, w, h, colorArg(color, Math::Color::white())); })
                    .method("drawRectOutline", [](CB &c, float x, float y, float w, float h, Value color, Value thickness)
                            { c.drawRectOutline(x, y, w, h, colorArg(color, Math::Color::white()), floatArg(thickness, 1.0f)); })
                    .method("drawLine", [](CB &c, float x0, float y0, float x1, float y1, Value color, Value thickness)
                            { c.drawLine2D(Math::Vec2(x0, y0), Math::Vec2(x1, y1), colorArg(color, Math::Color::white()), floatArg(thickness, 1.0f)); })
                    .method("drawImage", [](CB &c, Render::RenderTexturePtr rt, float x, float y, float w, float h, Value tint)
                            { c.drawImage(rt, x, y, w, h, colorArg(tint, Math::Color::white())); })
                    .method("drawTexture", [](CB &c, std::string path, float x, float y, float w, float h,
                                              Value tint, Value uv0, Value uv1, Value rotation_deg, Value blend, Value srgb)
                            {
                                const std::string resolved = resolveScriptAssetPath(path);
                                c.drawTexture(resolved, x, y, w, h,
                                              uv0.isNil() ? Math::Vec2(0.0f, 0.0f) : uv0.asVec2(),
                                              uv1.isNil() ? Math::Vec2(1.0f, 1.0f) : uv1.asVec2(),
                                              colorArg(tint, Math::Color::white()),
                                              blend2DArg(blend),
                                              floatArg(rotation_deg, 0.0f),
                                              srgb.isNil() ? true : srgb.asBool());
                            }, "(path, x, y, w, h, [tint], [vec2 uv0], [vec2 uv1], [rotation_deg], [blend: alpha|additive|premultiplied], [srgb=true])")
                    .method("drawText", [](CB &c, std::string text, float x, float y, Value size, Value color, Value align, Value outline, Value outline_color)
                            {
                                c.drawText(text, x, y, floatArg(size, 24.0f), colorArg(color, Math::Color::white()),
                                           alignArg(align, Text::TextAlign::Left), floatArg(outline, 0.0f),
                                           colorArg(outline_color, Math::Color::black()));
                            }, "(text, x, y, [size px], [color], [align], [outline 0..0.4], [outline color])")
                    .method("drawLine3D", [](CB &c, Math::Vec3 a, Math::Vec3 b, Value color, Value thickness)
                            { c.drawLine3D(a, b, colorArg(color, Math::Color::white()), floatArg(thickness, 0.02f)); })
                    .method("drawBox3D", [](CB &c, Math::Vec3 center, Math::Vec3 size, Value color, Value thickness)
                            {
                                Math::AABB box;
                                box.minPoint = center - size * 0.5f;
                                box.maxPoint = center + size * 0.5f;
                                box.valid = true;
                                c.drawBox3D(box, colorArg(color, Math::Color::white()), floatArg(thickness, 0.02f));
                            })
                    .method("drawQuad3D", [](CB &c, Value where, Math::Vec2 size, Value color, Value billboard)
                            {
                                if (where.type() == ValueType::Mat4) c.drawQuad3D(where.asMat4(), size, colorArg(color, Math::Color::white()));
                                else c.drawQuad3D(where.asVec3(), size, colorArg(color, Math::Color::white()), billboard.isNil() ? true : billboard.asBool());
                            }, "(vec3 center or mat4, vec2 size, [color], [billboard=true])")
                    .method("drawText3D", [](CB &c, std::string text, Value where, Value size, Value color, Value billboard, Value outline)
                            {
                                if (where.type() == ValueType::Mat4)
                                    c.drawText3D(text, where.asMat4(), floatArg(size, 0.3f), colorArg(color, Math::Color::white()),
                                                 Text::TextAlign::Center, floatArg(outline, 0.0f));
                                else
                                    c.drawText3D(text, where.asVec3(), floatArg(size, 0.3f), colorArg(color, Math::Color::white()),
                                                 billboard.isNil() ? true : billboard.asBool(), Text::TextAlign::Center, floatArg(outline, 0.0f));
                            }, "(text, vec3 position or mat4, [size], [color], [billboard=true], [outline])")
                    .constructor([](Value name) { return std::make_shared<CB>(name.isNil() ? "command_buffer" : name.asString()); },
                                 "(string name)");

                using S = Render::RenderSettings;
                registerClass<S>("RenderSettings", "Renderer configuration (live)")
                    .enumProperty("shading", names({"cook_torrance", "blinn_phong", "unlit"}), [](S &s) { return (int)s.shading_mode; },
                                  [](S &s, int v) { s.shading_mode = (Render::ShadingMode)v; })
                    .enumProperty("tonemap", names({"none", "reinhard", "aces"}), [](S &s) { return (int)s.tonemap_mode; },
                                  [](S &s, int v) { s.tonemap_mode = (Render::TonemapMode)v; })
                    .property("exposure", &S::exposure).range(0.05f, 8.0f)
                    .property("gamma", &S::gamma).range(1.0f, 3.0f)
                    .property("saturation", &S::saturation).range(0.0f, 2.0f)
                    .property("vignette", &S::vignette).range(0.0f, 1.0f)
                    .enumProperty("gaussian_compute_mode", names({"auto", "gpu", "cpu"}),
                                  [](S &s) { return (int)s.gaussian_compute_mode; },
                                  [](S &s, int v) { s.gaussian_compute_mode = (Render::GaussianComputeMode)v; })
                    .enumProperty("post_effect", names({"none", "invert", "grayscale", "sepia", "blur", "edge", "pixelate", "vignette",
                                                        "scanline", "chromatic", "tint", "posterize"}),
                                  [](S &s) { return (int)s.post_effect; }, [](S &s, int v) { s.post_effect = (Render::PostEffect)v; })
                    .property("post_params", &S::post_params)
                    .property("post_tint", &S::post_tint)
                    .property("ambient_color", &S::ambient_color)
                    .property("ambient_intensity", &S::ambient_intensity).range(0.0f, 4.0f)
                    .property("env_intensity", &S::env_intensity).range(0.0f, 8.0f)
                    .property("env_rotation", &S::env_rotation_degrees).range(0.0f, 360.0f)
                    .property("ibl", &S::use_ibl)
                    .property("skybox", &S::show_skybox)
                    .property("wireframe", &S::wireframe)
                    .property("frustum_culling", &S::frustum_culling)
                    .property("text_components", &S::draw_text_components)
                    .property("framegraph", &S::framegraph)
                    .property("shadows", &S::shadows_enabled)
                    .property("shadow_map_size", &S::shadow_map_size).range(256.0f, 4096.0f)
                    .property("shadow_cascades", &S::shadow_cascades).range(1.0f, 4.0f)
                    .property("shadow_max_distance", &S::shadow_max_distance).range(5.0f, 500.0f)
                    .property("shadow_cascade_lambda", &S::shadow_cascade_lambda).range(0.0f, 1.0f)
                    .property("shadow_strength", &S::shadow_strength).range(0.0f, 1.0f)
                    .property("shadow_pcf_radius", &S::shadow_pcf_radius).range(0.0f, 6.0f)
                    .property("shadow_debug_cascades", &S::shadow_debug_cascades)
                    .property("forward_plus", &S::forward_plus_enabled)
                    .property("forward_plus_tile_size", &S::forward_plus_tile_size).range(8.0f, 64.0f)
                    .property("forward_plus_heatmap", &S::forward_plus_debug_heatmap)
                    .property("ddgi", &S::ddgi)
                    .property("volume_fog", &S::volume_fog)
                    .property("volume_clouds", &S::volume_clouds)
                    .property("ddgi_strength", &S::ddgi_strength).range(0.0f, 5.0f)
                    .property("probe_spacing", &S::probe_spacing).range(0.5f, 12.0f)
                    .property("probe_center", &S::probe_center)
                    .property("probe_budget", &S::probe_budget).range(1.0f, 36.0f)
                    .property("volume_steps", &S::volume_steps).range(6.0f, 40.0f)
                    .property("fog_density", &S::fog_density).range(0.0f, 0.25f)
                    .property("fog_height", &S::fog_height).range(-100.0f, 100.0f)
                    .property("cloud_cover", &S::cloud_cover).range(0.0f, 1.0f)
                    .property("cloud_base", &S::cloud_base).range(-100.0f, 500.0f)
                    .property("vt_budget", &S::vt_budget).range(0, 8)
                    .property("vt_borders", &S::vt_borders)
                    .property("cloud_speed", &S::cloud_speed).range(-1.0f, 1.0f)
                    .property("taa", &S::taa_enabled)
                    .property("taa_blend", &S::taa_blend).range(0.0f, 0.96f)
                    .property("taa_variance_gamma", &S::taa_variance_gamma).range(0.5f, 3.0f)
                    .property("taa_sharpen", &S::taa_sharpen).range(0.0f, 0.5f)
                    .property("vrs", &S::vrs_enabled)
                    .property("dynamic_resolution", &S::dynamic_resolution)
                    .property("render_scale", &S::render_scale).range(0.5f, 1.f)
                    .property("min_render_scale", &S::min_render_scale).range(0.5f, 1.f)
                    .property("target_gpu_ms", &S::target_gpu_ms).range(0.25f, 100.f)
                    .property("async_compute", &S::async_compute)
                    .property("gpu_driven", &S::gpu_driven_enabled)
                    .property("gpu_cull", &S::gpu_cull_enabled)
                    .property("gpu_cull_freeze_camera", &S::gpu_cull_freeze_camera)
                    .property("gpu_cull_max_distance", &S::gpu_cull_max_distance).range(0.0f, 2000.0f)
                    .property("gpu_driven_min_batch", &S::gpu_driven_min_batch).range(1.0f, 64.0f)
                    .property("mesh_shader", &S::mesh_shader_enabled)
                    .property("meshlet_frustum_cull", &S::meshlet_frustum_cull)
                    .property("meshlet_cone_cull", &S::meshlet_cone_cull)
                    .property("meshlet_freeze_cull", &S::meshlet_freeze_cull)
                    .property("meshlet_debug_mode", &S::meshlet_debug_mode).range(0.0f, 2.0f)
                    .property("transparent_overdraw_view", &S::transparent_overdraw_view)
                    .property("transparent_batch_coalescing", &S::transparent_batch_coalescing)
                    .property("transparent_tight_billboards", &S::transparent_tight_billboards)
                    .property("transparent_alpha_discard", &S::transparent_alpha_discard)
                    .enumProperty("transparent_particle_resolution", names({"full", "half", "auto"}),
                                  [](S &s) { return (int)s.transparent_particle_resolution; },
                                  [](S &s, int v) { s.transparent_particle_resolution = (Render::TransparentResolution)std::clamp(v, 0, 2); })
                    .property("transparent_auto_half_res_fill", &S::transparent_auto_half_res_fill).range(0.25f, 32.0f)
                    .property("transparent_transmittance_cull", &S::transparent_transmittance_cull)
                    .property("transparent_max_particle_screen_size", &S::transparent_max_particle_screen_size).range(0.0f, 1.0f)
                    .property("transparent_overdraw_budget", &S::transparent_overdraw_budget).range(0.0f, 64.0f)
                    .enumProperty("pipeline", names({"forward", "custom"}), [](S &s) { return (int)s.pipeline_mode; },
                                  [](S &s, int v) { s.pipeline_mode = (Render::PipelineMode)v; });

                using Area = Platform::SafeArea;
                registerClass<Area>("SafeArea", "Logical insets and usable extent; does not change layout")
                    .readonly("available", [](Area &a) { return a.available; })
                    .readonly("left", [](Area &a) { return a.left; })
                    .readonly("top", [](Area &a) { return a.top; })
                    .readonly("right", [](Area &a) { return a.right; })
                    .readonly("bottom", [](Area &a) { return a.bottom; })
                    .readonly("width", [](Area &a) { return a.width; })
                    .readonly("height", [](Area &a) { return a.height; });

                using RS = Render::RenderSystem;
                registerClass<RS>("Renderer", "The render system: materials, meshes, render textures, command buffers")
                    .readonly("settings", [](RS &r) { return &r.settings(); })
                    .readonly("backend", [](RS &r) { return std::string(RHI::backendTypeName(r.device()->backend())); })
                    .readonly("width", [](RS &r) { return (int64_t)r.logicalWidth(); })
                    .readonly("height", [](RS &r) { return (int64_t)r.logicalHeight(); })
                    .readonly("safe_area", [](RS &r) {
                        const Platform::MobileViewport canvas{r.logicalWidth(), r.logicalHeight()};
                        const auto &ctx = context();
                        auto *window = ctx.engine && ctx.render == &r ? ctx.engine->window().handle() : nullptr;
                        return std::make_shared<Area>(canvas.safeArea(window));
                    }, "SafeArea snapshot; full logical viewport with available=false if unavailable")
                    .readonly("ibl_ready", [](RS &r) { return r.iblReady(); })
                    .readonly("material_count", [](RS &r) { return (int64_t)r.scene().materialCount(); })
                    .readonly("draw_calls", [](RS &r) { return (int64_t)r.stats().draw_calls; })
                    .readonly("triangles", [](RS &r) { return (int64_t)r.stats().triangles; })
                    .readonly("frame", [](RS &r) { return (int64_t)r.stats().frame_index; })
                    .readonly("active_lights", [](RS &r) { return (int64_t)r.stats().active_lights; })
                    .readonly("shadow_cascades", [](RS &r) { return (int64_t)r.stats().shadow_cascades; })
                    .readonly("fp_tiles_x", [](RS &r) { return (int64_t)r.stats().fp_tiles_x; })
                    .readonly("fp_tiles_y", [](RS &r) { return (int64_t)r.stats().fp_tiles_y; })
                    .readonly("fp_local_lights", [](RS &r) { return (int64_t)r.stats().fp_local_lights; })
                    .readonly("fp_max_lights_per_tile", [](RS &r) { return (int64_t)r.stats().fp_max_lights_per_tile; })
                    .readonly("fp_avg_lights_per_tile", [](RS &r) { return (double)r.stats().fp_avg_lights_per_tile; })
                    .readonly("hybrid_width", [](RS &r) { return int64_t(r.stats().hybrid_width); })
                    .readonly("hybrid_height", [](RS &r) { return int64_t(r.stats().hybrid_height); })
                    .readonly("ray_queues", [](RS &r) { return int64_t(r.stats().ray_queues); })
                    .readonly("ray_tile_capacity", [](RS &r) { return int64_t(r.stats().ray_tile_capacity); })
                    .readonly("ray_tile_overlay", [](RS &r) { return r.stats().ray_tile_overlay; })
                    .readonly("vt_textures", [](RS &r) { return int64_t(r.stats().streaming.textures); })
                    .readonly("vt_resident", [](RS &r) { return int64_t(r.stats().streaming.resident); })
                    .readonly("vt_capacity", [](RS &r) { return int64_t(r.stats().streaming.capacity); })
                    .readonly("vt_wanted", [](RS &r) { return int64_t(r.stats().streaming.wanted); })
                    .readonly("vt_pending", [](RS &r) { return int64_t(r.stats().streaming.pending); })
                    .readonly("vt_uploaded", [](RS &r) { return int64_t(r.stats().streaming.uploaded); })
                    .readonly("vt_upload_bytes", [](RS &r) { return int64_t(r.stats().streaming.upload_bytes); })
                    .readonly("vt_mip", [](RS &r) { return int64_t(r.stats().streaming.mip); })
                    .readonly("vt_evicted", [](RS &r) { return int64_t(r.stats().streaming.evicted); })
                    .readonly("vt_failed", [](RS &r) { return int64_t(r.stats().streaming.failed); })
                    .readonly("probe_count", [](RS &r) { return int64_t(r.stats().atmosphere.probes); })
                    .readonly("probe_updates", [](RS &r) { return int64_t(r.stats().atmosphere.updated); })
                    .readonly("probe_rays", [](RS &r) { return int64_t(r.stats().atmosphere.rays); })
                    .readonly("atmosphere_active", [](RS &r) { return r.stats().atmosphere.active; })
                    .readonly("taa_active", [](RS &r) { return r.stats().taa_active; })
                    .readonly("taa_history_frames", [](RS &r) { return (int64_t)r.stats().taa_history_frames; })
                    .readonly("skin_gpu", [](RS &r) { return (int64_t)r.stats().skin_gpu; })
                    .readonly("skin_cpu", [](RS &r) { return (int64_t)r.stats().skin_cpu; })
                    .readonly("skin_dispatches", [](RS &r) { return (int64_t)r.stats().skin_dispatches; })
                    .readonly("ik_solved", [](RS &r) { return (int64_t)r.stats().ik_solved; })
                    .readonly("lod_characters", [](RS &r) { return (int64_t)r.stats().lod_characters; })
                    .readonly("vrs_path", [](RS &r) { return std::string(r.stats().vrs.path); })
                    .readonly("vrs_width", [](RS &r) { return int64_t(r.stats().vrs.physical_width); })
                    .readonly("vrs_height", [](RS &r) { return int64_t(r.stats().vrs.physical_height); })
                    .readonly("scene_width", [](RS &r) { return int64_t(r.stats().scene_width); })
                    .readonly("scene_height", [](RS &r) { return int64_t(r.stats().scene_height); })
                    .readonly("output_width", [](RS &r) { return int64_t(r.stats().output_width); })
                    .readonly("output_height", [](RS &r) { return int64_t(r.stats().output_height); })
                    .readonly("render_scale", [](RS &r) { return double(r.stats().render_scale); })
                    .readonly("resolution_ms", [](RS &r) { return double(r.stats().resolution_ms); })
                    .readonly("resolution_source", [](RS &r) { return std::string(r.stats().resolution_source); })
                    .readonly("cull_queue", [](RS &r) { return std::string(r.stats().cull_queue.path); })
                    .readonly("cull_queue_reason", [](RS &r) { return std::string(r.stats().cull_queue.reason); })
                    .readonly("cull_dispatches", [](RS &r) { return (int64_t)r.stats().cull_queue.dispatches; })
                    .readonly("async_dispatches", [](RS &r) { return (int64_t)r.stats().cull_queue.async_dispatches; })
                    .readonly("async_submissions", [](RS &r) { return (int64_t)r.stats().cull_queue.submissions; })
                    .readonly("gpu_driven_batches", [](RS &r) { return (int64_t)r.stats().gpu_driven_batches; })
                    .readonly("gpu_driven_submitted", [](RS &r) { return (int64_t)r.stats().gpu_driven_submitted_instances; })
                    .readonly("gpu_driven_visible", [](RS &r) { return (int64_t)r.stats().gpu_driven_visible_instances; })
                    .readonly("gpu_driven_culled", [](RS &r) { return (int64_t)r.stats().gpu_driven_culled_instances; })
                    .readonly("gpu_driven_indirect_draws", [](RS &r) { return (int64_t)r.stats().gpu_driven_indirect_draws; })
                    .readonly("gpu_driven_shadow_draws", [](RS &r) { return (int64_t)r.stats().gpu_driven_shadow_indirect_draws; })
                    .readonly("gpu_driven_path", [](RS &r) { return std::string(r.stats().gpu_driven_path ? r.stats().gpu_driven_path : "off"); })
                    .readonly("meshlet_total", [](RS &r) { return (int64_t)r.stats().meshlet_total; })
                    .readonly("meshlet_visible", [](RS &r) { return (int64_t)r.stats().meshlet_visible; })
                    .readonly("meshlet_frustum_culled", [](RS &r) { return (int64_t)r.stats().meshlet_frustum_culled; })
                    .readonly("meshlet_cone_culled", [](RS &r) { return (int64_t)r.stats().meshlet_cone_culled; })
                    .readonly("meshlet_draws", [](RS &r) { return (int64_t)r.stats().meshlet_draws; })
                    .readonly("meshlet_path", [](RS &r) { return std::string(r.stats().meshlet_path ? r.stats().meshlet_path : "off"); })
                    .method("hybridMode", [](RS &r, Value id) {
                        auto *n = r.pipelineGraph().findNode(uint32_t(id.asInt()));
                        return int64_t(n && n->kind == Render::GraphNodeKind::HybridTrace ? n->mode : -1);
                    }, "read Hybrid flags by graph node id")
                    .method("setHybridMode", [](RS &r, Value id, Value flags) {
                        auto &graph = r.pipelineGraph();
                        auto *n = graph.findNode(uint32_t(id.asInt()));
                        const auto mode = flags.asInt();
                        if (!n || n->kind != Render::GraphNodeKind::HybridTrace || mode < 0 || mode > 15) return false;
                        n->mode = int(mode);
                        graph.markDirty();
                        return true;
                    }, "set Hybrid flags: 1 GI, 2 compare, 4 GPU queue, 8 tile overlay")
                    .method("resetTaaHistory", [](RS &r) { r.resetTaaHistory(); }, "reset temporal anti-aliasing history")
                    .method("resetFrozenCullFrustum", [](RS &r) { r.resetFrozenCullFrustum(); }, "recapture frozen GPU culling frustum")
                    .method("resetFrozenMeshletCull", [](RS &r) { r.resetFrozenMeshletCull(); }, "recapture frozen Meshlet culling camera")
                    .method("createMaterial", [](RS &r, Value name, Value shading)
                            {
                                auto m = r.scene().createMaterial(name.isNil() ? "material" : name.asString());
                                if (shading.type() == ValueType::String)
                                {
                                    const std::string s = shading.asString();
                                    if (s == "unlit") m->shading = Render::MaterialShading::Unlit;
                                    else if (s == "blinn_phong") m->shading = Render::MaterialShading::BlinnPhong;
                                    else if (s == "subsurface" || s == "sss") m->shading = Render::MaterialShading::Subsurface;
                                    else if (s == "cloth" || s == "sheen") m->shading = Render::MaterialShading::Cloth;
                                    else if (s == "surface_fx") m->shading = Render::MaterialShading::SurfaceFx;
                                    else if (s == "cook_torrance" || s == "lit" || s == "pbr") m->shading = Render::MaterialShading::CookTorrance;
                                }
                                return m;
                            }, "(name, [shading: default | lit/cook_torrance | blinn_phong | unlit | subsurface | cloth])")
                    .method("findMaterial", [](RS &r, std::string name) { return r.scene().findMaterial(name); })
                    .method("material", [](RS &r, int64_t index) { return r.scene().materialPtr((int32_t)index); })
                    .method("materials", [](RS &r)
                            {
                                std::vector<Render::MaterialPtr> out;
                                for (size_t i = 0; i < r.scene().materialCount(); ++i) out.push_back(r.scene().materialPtr((int32_t)i));
                                return out;
                            })
                    .method("createMesh", [](RS &, std::string kind, Value size, Value detail)
                            { return createMeshAsset(kind, floatArg(size, 1.0f), detail.isNil() ? 32 : (int)detail.asInt()); },
                            "(sphere | box | plane | torus, [size], [detail])")
                    .method("loadModel", [](RS &, std::string path) { return loadMeshAsset(path); }, "glTF / GLB / FBX / OBJ file")
                    .method("createRenderTexture", [](RS &r, std::string name, int64_t w, int64_t h, Value hdr, Value depth)
                            {
                                return r.createRenderTexture(name, (uint32_t)std::max<int64_t>(1, w), (uint32_t)std::max<int64_t>(1, h),
                                                             hdr.isNil() ? false : hdr.asBool(), depth.isNil() ? true : depth.asBool());
                            })
                    .method("createCommandBuffer", [](RS &, Value name)
                            { return std::make_shared<Render::CommandBuffer>(name.isNil() ? "command_buffer" : name.asString()); })
                    .method("addCommandBuffer", [](RS &r, Value event, Render::CommandBufferPtr cb) { r.addCommandBuffer(eventArg(event), cb); },
                            "(event: before_scene | after_opaque | after_transparent | before_post | after_post | overlay, CommandBuffer)")
                    .method("removeCommandBuffer", [](RS &r, Value event, Render::CommandBufferPtr cb) { r.removeCommandBuffer(eventArg(event), cb); })
                    .method("addCustomCommandBuffer", [](RS &r, Render::CommandBufferPtr cb) { r.addCustomCommandBuffer(cb); },
                            "builds the frame in pipeline = \"custom\" mode")
                    .method("removeCustomCommandBuffer", [](RS &r, Render::CommandBufferPtr cb) { r.removeCustomCommandBuffer(cb); })
                    .method("clearCommandBuffers", [](RS &r) { r.clearCommandBuffers(); })
                    .method("execute", [](RS &r, Render::CommandBufferPtr cb) { r.executeCommandBuffer(cb); }, "runs once on the next frame")
                    .method("immediate", [](RS &r, Value event) { return &r.immediate(eventArg(event)); },
                            "per-frame command buffer of `event` (cleared after every frame)")
                    .method("bakeIBL", [](RS &r, Value path)
                            {
                                return path.isNil() || path.asString().empty() ? r.bakeProceduralIBL({}) : r.bakeIBL(path.asString(), {});
                            })
                    .method("drawLine", [](RS &r, Math::Vec3 a, Math::Vec3 b, Value color) { r.drawLine(a, b, colorArg(color, Math::Color::white())); },
                            "debug line for the current frame (cleared after each frame)")
                    .method("drawBox", [](RS &r, Math::Vec3 center, Math::Vec3 half_extents, Value color)
                            {
                                Math::AABB box;
                                box.minPoint = center - half_extents;
                                box.maxPoint = center + half_extents;
                                box.valid = true;
                                r.drawBox(box, colorArg(color, Math::Color::white()));
                            }, "(vec3 center, vec3 half extents, [color])")
                    .method("clearDebugLines", [](RS &r) { r.clearDebugLines(); });
            }

            void registerEngine()
            {
                using RH = Physics::RayHit;
                registerClass<RH>("RayHit", "Result of a physics raycast or sphere sweep")
                    .readonly("entity", [](RH &h) { return entityValue(Reflect::context().world, h.entity); })
                    .readonly("point", [](RH &h) { return h.point; })
                    .readonly("normal", [](RH &h) { return h.normal; })
                    .readonly("distance", [](RH &h) { return h.distance; });

                using CT = Physics::Contact;
                registerClass<CT>("Contact", "Physics contact or trigger overlap from the latest solver step")
                    .readonly("a", [](CT &c) { return entityValue(Reflect::context().world, c.a); })
                    .readonly("b", [](CT &c) { return entityValue(Reflect::context().world, c.b); })
                    .readonly("point", [](CT &c) { return c.point; })
                    .readonly("normal", [](CT &c) { return c.normal; })
                    .readonly("penetration", [](CT &c) { return c.penetration; })
                    .readonly("impulse", [](CT &c) { return c.impulse; })
                    .readonly("trigger", [](CT &c) { return c.trigger; });

                using Ph = Physics::PhysicsSystem;
                registerClass<Ph>("Physics", "Rigid body physics world (gravity, contacts, impulses)")
                    .property("gravity", [](Ph &p) { return p.settings().gravity; },
                              [](Ph &p, Math::Vec3 g) { p.settings().gravity = g; })
                    .property("enabled", [](Ph &p) { return p.settings().enabled; },
                              [](Ph &p, bool v) { p.settings().enabled = v; })
                    .property("paused", [](Ph &p) { return p.paused(); }, [](Ph &p, bool v) { p.setPaused(v); })
                    .property("debug_draw", [](Ph &p) { return p.settings().debug_draw; },
                              [](Ph &p, bool v) { p.settings().debug_draw = v; })
                    .property("solver_iterations", [](Ph &p) { return (int64_t)p.settings().solver_iterations; },
                              [](Ph &p, int64_t v) { p.settings().solver_iterations = (uint32_t)std::max<int64_t>(1, v); })
                    .readonly("backend", [](Ph &p) { return std::string(p.activeBackend()); })
                    .readonly("terrain_colliders", [](Ph &p) { return int64_t(p.terrainColliderCount()); })
                    .readonly("body_count", [](Ph &p) { return (int64_t)p.bodyCount(); })
                    .readonly("dynamic_bodies", [](Ph &p) { return (int64_t)p.dynamicBodyCount(); })
                    .readonly("contacts", [](Ph &p) { return (int64_t)p.contactCount(); })
                    .readonly("triggers", [](Ph &p) { return (int64_t)p.triggerCount(); })
                    .readonly("step_ms", [](Ph &p) { return p.stepTimeMs(); })
                    .method("applyImpulse", [](Ph &p, ECS::Entity e, Math::Vec3 impulse, Value point)
                            {
                                ECS::World *w = Reflect::context().world;
                                if (!w || !w->isAlive(e)) return false;
                                const ECS::TransformComponent *t = w->getComponent<ECS::TransformComponent>(e);
                                Math::Vec3 at = point.isNil() && t ? t->position : point.asVec3();
                                return p.applyImpulse(*w, e, impulse, at);
                            }, "(Entity, vec3 impulse, [vec3 world point])")
                    .method("stepOnce", [](Ph &p)
                            {
                                ECS::World *w = Reflect::context().world;
                                if (w) p.stepOnce(*w);
                            }, "advances one fixed step while paused")
                    .method("rayCast", [](Ph &p, Math::Vec3 origin, Math::Vec3 direction, Value max_dist) -> Value
                            {
                                ECS::World *w = Reflect::context().world;
                                if (!w) return Value();
                                Physics::RayHit hit;
                                if (!p.rayCast(*w, origin, direction, floatArg(max_dist, 1000.0f), hit)) return Value();
                                return Value(refShared(std::make_shared<Physics::RayHit>(hit)));
                            }, "(vec3 origin, vec3 direction, [max_distance=1000]) -> RayHit or nil")
                    .method("sweepSphere", [](Ph &p, Math::Vec3 from, Math::Vec3 to, float radius) -> Value
                            {
                                ECS::World *w = Reflect::context().world;
                                if (!w) return Value();
                                Physics::SweepHit hit;
                                if (!p.sweepSphere(*w, from, to, radius, hit)) return Value();
                                return Value(refShared(std::make_shared<Physics::RayHit>(hit)));
                            }, "(vec3 from, vec3 to, radius) -> RayHit or nil")
                    .method("contactsList", [](Ph &p)
                            {
                                std::vector<Value> out;
                                out.reserve(p.contacts().size());
                                for (const Physics::Contact &c : p.contacts())
                                    out.push_back(Value(refShared(std::make_shared<Physics::Contact>(c))));
                                return Value::list(std::move(out));
                            }, "all contacts and trigger overlaps from the latest physics step")
                    .method("contactsFor", [](Ph &p, ECS::Entity e)
                            {
                                std::vector<Value> out;
                                for (const Physics::Contact &c : p.contacts())
                                {
                                    if (c.a == e || c.b == e)
                                        out.push_back(Value(refShared(std::make_shared<Physics::Contact>(c))));
                                }
                                return Value::list(std::move(out));
                            }, "(Entity) -> list of Contact involving the entity");

                using AS = Audio::AudioServer;
                registerClass<AS>("AudioServer", "Godot-style bus DAG, DSP effects, spatial audio & FFT server")
                    .readonly("sample_rate", [](AS &a) { return (int64_t)a.sampleRate(); })
                    .readonly("bus_count", [](AS &a) { return (int64_t)a.busCount(); })
                    .readonly("active_voices", [](AS &a) { return (int64_t)a.activeVoiceCount(); })
                    .property("playback_speed_scale", [](AS &a) { return a.playbackSpeedScale(); },
                              [](AS &a, float s) { a.setPlaybackSpeedScale(s); })
                    .method("addBus", [](AS &a, std::string name) { return (int64_t)a.addBus(name); })
                    .method("removeBus", [](AS &a, int64_t idx) { return a.removeBus((int)idx); })
                    .method("getBusIndex", [](AS &a, std::string name) { return (int64_t)a.getBusIndex(name); })
                    .method("getBusName", [](AS &a, int64_t idx) { return a.getBusName((int)idx); })
                    .method("setBusSend", [](AS &a, int64_t idx, std::string send) { return a.setBusSend((int)idx, send); })
                    .method("getBusVolumeDb", [](AS &a, int64_t idx) { return a.getBusVolumeDb((int)idx); })
                    .method("setBusVolumeDb", [](AS &a, int64_t idx, float db) { a.setBusVolumeDb((int)idx, db); })
                    .method("setBusMute", [](AS &a, int64_t idx, bool m) { a.setBusMute((int)idx, m); })
                    .method("setBusSolo", [](AS &a, int64_t idx, bool s) { a.setBusSolo((int)idx, s); })
                    .method("setBusBypassEffects", [](AS &a, int64_t idx, bool b) { a.setBusBypassEffects((int)idx, b); })
                    .method("setBusDucking", [](AS &a, int64_t idx, std::string src, Value thresh, Value amt)
                            {
                                Audio::BusDuckingConfig cfg;
                                cfg.source_bus = std::move(src);
                                cfg.threshold_db = floatArg(thresh, -24.0f);
                                cfg.amount_db = floatArg(amt, -10.0f);
                                a.setBusDucking((int)idx, cfg);
                            }, "(bus_idx, source_bus, [threshold_db=-24], [amount_db=-10])")
                    .method("saveSnapshot", [](AS &a, std::string name) { a.saveSnapshot(name); })
                    .method("applySnapshot", [](AS &a, std::string name, Value fade) {
                        return a.applySnapshot(name, floatArg(fade, 0.0f));
                    }, "(name, [fade_seconds=0]) -> bool")
                    .readonly("active_snapshot", [](AS &a) { return a.activeSnapshotName(); })
                    .method("loadBusLayout", [](AS &a, std::string path) {
                        return a.loadBusLayoutFile(resolveScriptAssetPath(path));
                    })
                    .method("saveBusLayout", [](AS &a, std::string path) {
                        return a.saveBusLayoutFile(resolveScriptAssetPath(path));
                    })
                    .method("playFile", [](AS &a, std::string path, Value volume_db, Value bus, Value pitch, Value loop) -> int64_t
                            {
                                const std::string resolved = resolveScriptAssetPath(path);
                                Audio::AudioStreamPtr stream = a.loadStream(resolved, true);
                                if (!stream) return 0;
                                Audio::VoiceParams vp;
                                vp.volume_db = floatArg(volume_db, 0.0f);
                                vp.pitch_scale = floatArg(pitch, 1.0f);
                                vp.loop = loop.isNil() ? false : loop.asBool();
                                if (bus.type() == ValueType::String && !bus.asString().empty())
                                    vp.bus = bus.asString();
                                return (int64_t)a.play(stream, vp);
                            }, "(path, [volume_db=0], [bus=\"Master\"], [pitch=1], [loop=false]) -> voice_id")
                    .method("stopVoice", [](AS &a, int64_t id) { a.stop((Audio::VoiceId)id); }, "(voice_id)")
                    .method("isVoicePlaying", [](AS &a, int64_t id) { return a.isPlaying((Audio::VoiceId)id); }, "(voice_id) -> bool")
                    .method("stopAll", [](AS &a) { a.stopAll(); });

                using AP = Assets::AssetPipeline;
                registerClass<AP>("AssetPipeline", "Godot-style asset import pipeline, sidecars & auto-reimport")
                    .readonly("asset_root", [](AP &p) { return p.assetRoot(); })
                    .readonly("imported_dir", [](AP &p) { return p.importedDir(); })
                    .readonly("asset_count", [](AP &p) { return (int64_t)p.assetCount(); })
                    .property("auto_reimport", [](AP &p) { return p.autoReimport(); },
                              [](AP &p, bool en) { p.setAutoReimport(en); })
                    .method("scan", [](AP &p) { return (int64_t)p.scan(); })
                    .method("reimport", [](AP &p, std::string path) { return p.reimport(path); })
                    .method("reimportAll", [](AP &p, bool sidecars) { return (int64_t)p.reimportAll(sidecars); })
                    .method("setFolderIgnored", [](AP &p, std::string folder, bool ig) { return p.setFolderIgnored(folder, ig); })
                    .method("isFolderIgnored", [](AP &p, std::string folder) { return p.isFolderIgnored(folder); })
                    .method("setImportType", [](AP &p, std::string path, std::string type_name)
                            {
                                Assets::ImportResourceType t{};
                                if (!Assets::parseImportResourceType(type_name, t)) return false;
                                return p.setAssetImportType(path, t, false, true);
                            });

                registerClass<Engine>("Engine", "Engine facade (frame loop, window, subsystems)")
                    .readonly("fps", [](Engine &e) { return e.fps(); })
                    .readonly("frame_time_ms", [](Engine &e) { return e.frameTimeMs(); })
                    .readonly("frame", [](Engine &e) { return (int64_t)e.frameCount(); })
                    .readonly("time", [](Engine &e) { return e.uptimeSeconds(); })
                    .readonly("window_width", [](Engine &e) { return (int64_t)(e.render().hasLogicalViewportOverride() ? e.render().logicalWidth() : e.window().width()); })
                    .readonly("window_height", [](Engine &e) { return (int64_t)(e.render().hasLogicalViewportOverride() ? e.render().logicalHeight() : e.window().height()); })
                    .readonly("last_scene_error", [](Engine &e) { return e.lastSceneError(); })
                    .readonly("script_errors", [](Engine &e)
                            {
                                std::vector<Value> out;
                                for (const std::string &err : e.collectScriptErrors()) out.emplace_back(err);
                                return Value::list(std::move(out));
                            })
                    .readonly("backend", [](Engine &e) { return std::string(RHI::backendTypeName(e.device()->backend())); })
                    .readonly("device", [](Engine &e) { return e.device()->info().device_name; })
                    .readonly("world", [](Engine &e) { return &e.world(); })
                    .readonly("renderer", [](Engine &e) { return &e.render(); })
                    .readonly("physics", [](Engine &e) { return &e.physics(); })
                    .readonly("audio", [](Engine &e) { return &e.audio(); })
                    .readonly("assets", [](Engine &e) { return &e.assets(); })
                    .readonly("storage", [](Engine &e) { return &e.storage(); })
                    .readonly("game_ui", [](Engine &e) { return &e.gameUI(); })
                    .method("quit", [](Engine &e) { e.requestQuit(); })
                    .method("screenshot", [](Engine &e, std::string path) { return e.saveScreenshot(path); })
                    .method("loadScene", [](Engine &e, std::string path, Value clear_world, Value asset_root)
                            {
                                e.requestLoadScene(path,
                                                   asset_root.type() == ValueType::String ? asset_root.asString() : "",
                                                   clear_world.isNil() ? true : clear_world.asBool());
                                return true;
                            }, "(scene_path, [clear_world=true], [asset_root]) -> queues safe transition on next tick")
                    .method("clearScriptErrors", [](Engine &e) { e.clearScriptErrors(); })
                    .method("spawnModel", [](Engine &e, std::string path, Value pos, Value scale, Value name)
                            {
                                ECS::Entity ent = e.spawnModel(path, pos.isNil() ? Math::Vec3(0.0f) : pos.asVec3(), floatArg(scale, 1.0f),
                                                               name.isNil() ? "" : name.asString());
                                return entityValue(&e.world(), ent);
                            }, "(path, [vec3 position], [scale], [name]) -> Entity");

                using GS = Game::GameStorage;
                registerClass<GS>("Storage", "Cross-platform persistent key-value save storage")
                    .readonly("namespace", [](GS &s) { return s.storageNamespace(); })
                    .readonly("count", [](GS &s) { return (int64_t)s.count(); })
                    .method("setNamespace", [](GS &s, std::string ns) { s.setNamespace(ns); }, "(string namespace)")
                    .method("get", [](GS &s, std::string key, Value fallback) { return s.get(key, fallback); },
                            "(key, [default_value]) -> value")
                    .method("set", [](GS &s, std::string key, Value val) { return s.set(key, val); },
                            "(key, bool|int|float|string|nil) -> bool")
                    .method("has", [](GS &s, std::string key) { return s.has(key); }, "(key) -> bool")
                    .method("remove", [](GS &s, std::string key) { return s.remove(key); }, "(key) -> bool")
                    .method("clear", [](GS &s) { s.clear(); })
                    .method("keys", [](GS &s)
                            {
                                std::vector<Value> out;
                                for (const std::string &k : s.keys()) out.emplace_back(k);
                                return Value::list(std::move(out));
                            })
                    .method("load", [](GS &s) { return s.load(); })
                    .method("flush", [](GS &s) { return s.flush(); });

                using GUI = Game::GameUI;
                registerClass<GUI>("GameUI", "Lightweight 4-backend in-game 2D UI canvas (menus, HUD, buttons, bars)")
                    .readonly("hovered_any", [](GUI &u) { return u.hoveredAny(); })
                    .readonly("clicked_id", [](GUI &u) { return u.clickedId(); })
                    .readonly("widget_count", [](GUI &u) { return (int64_t)u.widgetCount(); })
                    .method("begin", [](GUI &u) { u.begin(); }, "begins a UI frame and snapshots pointer state")
                    .method("buttonDown", [](GUI &u, std::string id) { return u.buttonDown(id); },
                            "Call after button(id, ...) this frame: held inside the button. Combine with clicked for fast taps.")
                    .method("clear", [](GUI &u) { u.clear(); }, "clears all UI draw commands and widgets")
                    .method("joystick", [](GUI &u, std::string id, float x, float y, float radius, Value dead_zone) {
                        return u.joystick(id, x, y, radius, floatArg(dead_zone, .12f));
                    }, "(id, center_x, center_y, radius, [dead_zone=0.12]) -> vec2, unit disk, positive y down")
                    .method("panel", [](GUI &u, float x, float y, float w, float h, Value bg, Value border, Value border_px)
                            {
                                u.panel(x, y, w, h,
                                        colorArg(bg, Math::Color(0.08f, 0.10f, 0.15f, 0.85f)),
                                        colorArg(border, Math::Color(0.30f, 0.45f, 0.72f, 0.90f)),
                                        floatArg(border_px, 2.0f));
                            }, "(x, y, w, h, [bg_color], [border_color], [border_px=2])")
                    .method("label", [](GUI &u, std::string text, float x, float y, Value size, Value col, Value align, Value outline)
                            {
                                u.label(text, x, y, floatArg(size, 22.0f),
                                        colorArg(col, Math::Color::white()),
                                        alignArg(align, Text::TextAlign::Left),
                                        floatArg(outline, 0.12f));
                            }, "(text, x, y, [size=22], [color], [align: left|center|right], [outline=0.12])")
                    .method("button", [](GUI &u, std::string id, std::string text, float x, float y, float w, float h,
                                         Value bg, Value hover_bg, Value text_col, Value font_size)
                            {
                                // Legacy scripts often put a numeric border width (0) in
                                // the text slot. Never reinterpret an explicit color(0,0,0).
                                const bool auto_contrast = text_col.isNil() || (text_col.isNumber() && text_col.asFloat() == 0);
                                return u.button(id, text, x, y, w, h,
                                                colorArg(bg, Math::Color(0.16f, 0.24f, 0.38f, 0.94f)),
                                                colorArg(hover_bg, Math::Color(0.24f, 0.38f, 0.58f, 0.98f)),
                                                colorArg(text_col, Math::Color::white()),
                                                floatArg(font_size, 20.0f), auto_contrast);
                            }, "(id, label, x, y, w, h, [bg], [hover_bg], [text_color], [font_size=20]) -> bool clicked. "
                               "Use color(r,g,b,a) for explicit text, nil for auto contrast. Text shrinks to fit.")
                    .method("image", [](GUI &u, std::string path, float x, float y, float w, float h, Value tint, Value uv0, Value uv1)
                            {
                                const Math::Color color = colorArg(tint, Math::Color::white());
                                if (uv0.isNil() && uv1.isNil())
                                    u.image(path, x, y, w, h, color);
                                else
                                    u.image(path, x, y, w, h,
                                            uv0.isNil() ? Math::Vec2(0.0f) : uv0.asVec2(),
                                            uv1.isNil() ? Math::Vec2(1.0f) : uv1.asVec2(), color);
                            }, "(asset_path, x, y, w, h, [tint], [vec2 uv0], [vec2 uv1]). Normalized UVs; "
                               "vec2(0,0), vec2(1,1) forces the whole image. Use spriteFrame for horizontal sheets.")
                    .method("spriteFrame", [](GUI &u, Value path, Value x, Value y, Value w, Value h, Value frames, Value frame, Value tint)
                            {
                                if (path.type() != ValueType::String || !x.isNumber() || !y.isNumber() || !w.isNumber() ||
                                    !h.isNumber() || !frames.isNumber() || !frame.isNumber()) return false;
                                if (!tint.isNil() && tint.type() != ValueType::Color && tint.type() != ValueType::Vec3 &&
                                    tint.type() != ValueType::Vec4) return false;
                                // Check before conversion: tolerant integer conversion truncates fractions.
                                const double n = frames.asFloat(), i = frame.asFloat();
                                if (!(n >= 1 && n <= 4096 && i >= 0 && i < n) || n != std::trunc(n) || i != std::trunc(i))
                                    return false;
                                return u.spriteFrame(path.asString(), (float)x.asFloat(), (float)y.asFloat(),
                                                     (float)w.asFloat(), (float)h.asFloat(), (int)n, (int)i,
                                                     colorArg(tint, Math::Color::white()));
                            }, "(path, x, y, w, h, frames, frame, [tint]) -> bool recorded. One horizontal strip of "
                               "1..4096 equal cells, 0-based frame in [0, frames). Invalid input draws nothing. "
                               "Example: game_ui:spriteFrame(path, x, y, 48, 48, 8, math.floor(t * 10) % 8)")
                    .method("progressBar", [](GUI &u, float x, float y, float w, float h, float ratio, Value fill, Value bg, Value border)
                            {
                                u.progressBar(x, y, w, h, ratio,
                                              colorArg(fill, Math::Color(0.22f, 0.82f, 0.45f, 1.0f)),
                                              colorArg(bg, Math::Color(0.12f, 0.14f, 0.18f, 0.90f)),
                                              colorArg(border, Math::Color(0.35f, 0.40f, 0.50f, 0.95f)));
                            }, "(x, y, w, h, ratio_0_1, [fill_color], [bg_color], [border_color])")
                    .method("widgetsJson", [](GUI &u) { return u.widgetsJson(); },
                            "JSON snapshot for playtest; sheet_fallback and contrast_fallback appear only when applied.");

                using Touch = Platform::TouchPoint;
                registerClass<Touch>("TouchPoint", "One contact in logical canvas coordinates")
                    .readonly("touch_id", [](Touch &p) { return p.touch_id; })
                    .readonly("finger_id", [](Touch &p) { return p.finger_id; })
                    .readonly("start", [](Touch &p) { return p.start; })
                    .readonly("position", [](Touch &p) { return p.position; })
                    .readonly("delta", [](Touch &p) { return p.delta; }, "net movement this frame")
                    .readonly("down", [](Touch &p) { return p.down; })
                    .readonly("pressed", [](Touch &p) { return p.pressed; })
                    .readonly("moved", [](Touch &p) { return p.moved; })
                    .readonly("released", [](Touch &p) { return p.released; })
                    .readonly("cancelled", [](Touch &p) { return p.cancelled; });

                using In = Platform::InputSystem;
                registerClass<In>("Input", "Keyboard / mouse / touch state of the current frame")
                    .readonly("touch_enabled", [](In &i) { return i.touchEnabled(); },
                              "Touch canvas active, even before the first contact or between touches")
                    .readonly("touches", [](In &i) {
                        std::vector<std::shared_ptr<Touch>> points;
                        points.reserve(i.touches().size());
                        for (const auto &p : i.touches()) points.push_back(std::make_shared<Touch>(p));
                        return points;
                    }, "TouchPoint snapshots in press order, including contacts released this frame")
                    .readonly("mouse", [](In &i) { return i.gameplayMousePosition(); }, "window or Game-viewport local points")
                    .readonly("mouse_delta", [](In &i) { return i.mouseDelta(); })
                    .readonly("wheel", [](In &i) { return i.wheelDelta(); })
                    .readonly("ui_wants_mouse", [](In &i) { return i.hasViewportMouseMap() ? !i.viewportMouseHovered() : i.ui_wants_mouse; })
                    .readonly("ui_wants_keyboard", [](In &i) { return i.ui_wants_keyboard; })
                    .readonly("any_key_pressed", [](In &i) { return i.anyKeyPressed(); })
                    .readonly("text_input", [](In &i) { return i.textInput(); })
                    .method("key", [](In &i, std::string name) { return i.keyDown(keyArg(name)); }, "true while the key is held (SDL key names)")
                    .method("keyPressed", [](In &i, std::string name) { return i.keyPressed(keyArg(name)); }, "true on the frame the key went down")
                    .method("keyReleased", [](In &i, std::string name) { return i.keyReleased(keyArg(name)); }, "true on the frame the key went up")
                    .method("button", [](In &i, int64_t button) { return i.gameplayMouseDown((int)button); }, "0 left, 1 middle, 2 right")
                    .method("mousePressed", [](In &i, int64_t button) { return i.gameplayMousePressed((int)button); })
                    .method("mouseReleased", [](In &i, int64_t button) { return i.gameplayMouseReleased((int)button); });
            }
        } // namespace

        void registerEngineTypes()
        {
            static bool done = false;
            if (done) return;
            done = true;
            registerMath();
            registerEcs();
            registerVision();
            registerRendering();
            registerEngine();
        }

    } // namespace Reflect
} // namespace Genesis
