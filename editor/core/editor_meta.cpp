/*
 * Genesis Render Editor - Node metadata, hierarchy visibility & world-space math
 */
#include "editor/core/editor_meta.hpp"
#include "game/world_2d.hpp"
#include "game/terrain.hpp"
#include "game/ui_layout.hpp"
#include "vision/vision_components.hpp"

#include <algorithm>
#include <cmath>

namespace Genesis
{
    namespace Editor
    {
        const char *nodeKindName(EditorNodeKind kind)
        {
            switch (kind)
            {
            case EditorNodeKind::Node3D: return "Node3D";
            case EditorNodeKind::MeshInstance3D: return "MeshInstance3D";
            case EditorNodeKind::Camera3D: return "Camera3D";
            case EditorNodeKind::DirectionalLight3D: return "DirectionalLight3D";
            case EditorNodeKind::OmniLight3D: return "OmniLight3D";
            case EditorNodeKind::SpotLight3D: return "SpotLight3D";
            case EditorNodeKind::ParticleEmitter3D: return "ParticleEmitter3D";
            case EditorNodeKind::TrailRenderer3D: return "TrailRenderer3D";
            case EditorNodeKind::Label3D: return "Label3D";
            case EditorNodeKind::WorldEnvironment: return "WorldEnvironment";
            case EditorNodeKind::RigidBody3D: return "RigidBody3D";
            case EditorNodeKind::AudioStreamPlayer3D: return "AudioStreamPlayer3D";
            case EditorNodeKind::AudioListener3D: return "AudioListener3D";
            case EditorNodeKind::Node2D: return "Node2D";
            case EditorNodeKind::Sprite2D: return "Sprite2D";
            case EditorNodeKind::ColorRect2D: return "ColorRect";
            case EditorNodeKind::Label2D: return "Label2D";
            case EditorNodeKind::AudioStreamPlayer2D: return "AudioStreamPlayer2D";
            case EditorNodeKind::TileMap: return "TileMap";
            case EditorNodeKind::Camera2D: return "Camera2D";
            case EditorNodeKind::Physics2D: return "Physics2D";
            case EditorNodeKind::UILayout: return "UILayout";
            case EditorNodeKind::UIWidget: return "UIWidget";
            default: return "Node3D";
            }
        }

        const char *nodeKindCategory(EditorNodeKind kind)
        {
            if (isNodeKind2D(kind)) return "2D / CanvasItem";
            switch (kind)
            {
            case EditorNodeKind::Node3D: return "3D / Spatial";
            case EditorNodeKind::MeshInstance3D: return "3D / Visual";
            case EditorNodeKind::Label3D: return "3D / Visual";
            case EditorNodeKind::ParticleEmitter3D: return "3D / VFX";
            case EditorNodeKind::TrailRenderer3D: return "3D / VFX";
            case EditorNodeKind::Camera3D: return "3D / Camera & Env";
            case EditorNodeKind::WorldEnvironment: return "3D / Camera & Env";
            case EditorNodeKind::DirectionalLight3D:
            case EditorNodeKind::OmniLight3D:
            case EditorNodeKind::SpotLight3D: return "3D / Lighting";
            case EditorNodeKind::RigidBody3D: return "3D / Physics";
            case EditorNodeKind::AudioStreamPlayer3D:
            case EditorNodeKind::AudioListener3D: return "3D / Audio";
            default: return "3D / Spatial";
            }
        }

        const char *nodeKindDescription(EditorNodeKind kind)
        {
            switch (kind)
            {
            case EditorNodeKind::Node3D: return "Base 3D spatial transform node; any ECS component can be attached.";
            case EditorNodeKind::MeshInstance3D: return "3D mesh primitive or imported glTF/GLB/OBJ model with dedicated PBR material.";
            case EditorNodeKind::Camera3D: return "Perspective or orthographic 3D camera with optional Orbit/Fly controller.";
            case EditorNodeKind::DirectionalLight3D: return "Infinite sun/moon directional light with cascaded/orthographic shadow support.";
            case EditorNodeKind::OmniLight3D: return "Point light emitting in all directions within configurable attenuation range.";
            case EditorNodeKind::SpotLight3D: return "Cone spotlight with inner and outer falloff angles.";
            case EditorNodeKind::ParticleEmitter3D: return "Full 3D VFX particle emitter (gradients, size curves, bursts, turbulence, collisions).";
            case EditorNodeKind::TrailRenderer3D: return "World-space 3D ribbon trail renderer for weapons, projectiles and skill arcs.";
            case EditorNodeKind::Label3D: return "World-space SDF text label with outline and optional camera billboarding.";
            case EditorNodeKind::WorldEnvironment: return "Equirectangular HDR skybox and prefiltered specular/diffuse IBL.";
            case EditorNodeKind::RigidBody3D: return "Physics actor pre-configured with RigidBody + Collider + visual Box mesh.";
            case EditorNodeKind::AudioStreamPlayer3D: return "3D spatial audio emitter with distance attenuation, Doppler & air absorption.";
            case EditorNodeKind::AudioListener3D: return "3D spatial audio listener anchor.";
            case EditorNodeKind::Node2D: return "Base 2D CanvasItem transform container.";
            case EditorNodeKind::Sprite2D: return "2D textured sprite or animated sprite-sheet item (exports cleanly to .gpkg).";
            case EditorNodeKind::ColorRect2D: return "2D tinted rectangle panel / HUD backdrop.";
            case EditorNodeKind::Label2D: return "2D screen-space HUD text label (exports cleanly to .gpkg).";
            case EditorNodeKind::AudioStreamPlayer2D: return "2D stereo panned positional audio player.";
            case EditorNodeKind::TileMap: return "Paintable world tiles with atlas and collision.";
            case EditorNodeKind::Camera2D: return "World camera with follow target, zoom and limits.";
            case EditorNodeKind::Physics2D: return "Static or moving 2D box with an optional texture.";
            case EditorNodeKind::UILayout: return "Responsive 2D UI anchor, flex, grid or scroll container.";
            case EditorNodeKind::UIWidget: return "Interactive 2D UI control (label, button, toggle, slider, input).";
            default: return "";
            }
        }

        EditorNodeKind nodeKindFromName(const std::string &name)
        {
            for (uint32_t i = 0; i < (uint32_t)EditorNodeKind::Count; ++i)
            {
                const auto k = (EditorNodeKind)i;
                if (name == nodeKindName(k)) return k;
            }
            if (name == "ColorRect2D") return EditorNodeKind::ColorRect2D;
            if (name == "Environment") return EditorNodeKind::WorldEnvironment;
            if (name == "Label") return EditorNodeKind::Label2D;
            return EditorNodeKind::Node3D;
        }

        bool isNodeKind2D(EditorNodeKind kind)
        {
            return kind == EditorNodeKind::Node2D ||
                   kind == EditorNodeKind::Sprite2D ||
                   kind == EditorNodeKind::ColorRect2D ||
                   kind == EditorNodeKind::Label2D ||
                   kind == EditorNodeKind::AudioStreamPlayer2D || kind == EditorNodeKind::TileMap ||
                   kind == EditorNodeKind::Camera2D || kind == EditorNodeKind::Physics2D ||
                   kind == EditorNodeKind::UILayout || kind == EditorNodeKind::UIWidget;
        }

        bool isNodeKind3D(EditorNodeKind kind)
        {
            return !isNodeKind2D(kind);
        }

        Math::Vec2 CanvasItem2D::extent(float aspect) const
        {
            const auto &size = transform.size;
            if (source == CanvasSource::TileMap || source == CanvasSource::Camera2D ||
                source == CanvasSource::Physics2D || source == CanvasSource::UILayout)
                return size;
            if (source == CanvasSource::CanvasItem)
                return {std::max(4.f, size.x * scale.x), std::max(4.f, size.y * scale.y)};
            return {size.x, aspect > 0 && std::isfinite(aspect) ? size.x / aspect : size.x};
        }

        bool readCanvasItem2D(const ECS::World &world, ECS::Entity e, CanvasItem2D &out, CanvasSource requested,
                              Math::Vec2 design_size)
        {
            const auto *m = metaOf(world, e);
            if (!m || m->hidden_internal) return false;
            if (!isVisibleInTree(world, e)) return false;
            if (requested == CanvasSource::CanvasItem)
            {
                if (auto *map = world.getComponent<ECS::TileMapComponent>(e))
                {
                    out = {CanvasSource::TileMap, {map->position, map->extent()}, {1, 1}, map->tint, map->z_index};
                    return map->visible;
                }
                if (auto *body = world.getComponent<ECS::Body2DComponent>(e))
                {
                    out = {CanvasSource::Physics2D, {body->position, body->size}, {1, 1}, body->tint, body->z_index};
                    return body->visible;
                }
                if (auto *camera = world.getComponent<ECS::Camera2DComponent>(e))
                {
                    const auto view = Game::cameraView(world, design_size, camera, true);
                    out = {CanvasSource::Camera2D, {view.origin, view.extent}, {1, 1}, camera->background, 100001};
                    return true;
                }
                if (auto *uil = world.getComponent<ECS::UILayoutComponent>(e))
                {
                    if (!uil->visible || !uil->tree_visible) return false;
                    const Math::Vec2 pos = uil->layout_visible ? Math::Vec2(uil->rect.x, uil->rect.y) : uil->offset;
                    const Math::Vec2 sz = uil->layout_visible ? Math::Vec2(uil->rect.z, uil->rect.w) : uil->size;
                    const auto *uiw = world.getComponent<ECS::UIWidgetComponent>(e);
                    out = {CanvasSource::UILayout, {pos, sz}, {1, 1}, uiw ? uiw->bg_color : Math::Color::white(),
                           50000 + uil->z_index};
                    return true;
                }
            }
            const auto *sp = world.getComponent<ECS::SpriteAnimationComponent>(e);
            const auto *vid = world.getComponent<ECS::VideoComponent>(e);
            if (!sp && !vid && !isNodeKind2D(m->kind)) return false;

            auto readMedia = [&](const auto *media, CanvasSource source) {
                if (!media || !media->screen_space || !media->visible || !media->tree_visible || !(media->size > 0))
                    return false;
                const auto &p = media->screen_position;
                out = {source, {{p.x, p.y}, {media->size, 0.f}, media->rotation_degrees},
                       {1.f, 1.f}, media->tint, media->z_index};
                return true;
            };
            // Hidden or world-space media must not leak a static Sprite2D fallback.
            if (requested == CanvasSource::Sprite) return readMedia(sp, requested);
            if (requested == CanvasSource::Video) return readMedia(vid, requested);
            if (sp || vid)
                return readMedia(vid, CanvasSource::Video) || readMedia(sp, CanvasSource::Sprite);
            out = {CanvasSource::CanvasItem, {m->canvas_pos, m->canvas_size, m->canvas_rot_deg},
                   m->canvas_scale, m->canvas_color, m->z_index};
            return true;
        }

        void setCanvasTransform2D(ECS::World &world, ECS::Entity e, CanvasSource source,
                                  const CanvasTransform2D &transform)
        {
            // Keep undo targeted to the original component, even after a structural edit.
            auto writeMedia = [&](auto *media) {
                if (!media) return;
                media->screen_position.x = transform.position.x;
                media->screen_position.y = transform.position.y;
                media->rotation_degrees = transform.rotation_degrees;
                media->size = transform.size.x;
            };
            if (source == CanvasSource::TileMap)
            {
                if (auto *map = world.getComponent<ECS::TileMapComponent>(e)) map->position = transform.position;
            }
            else if (source == CanvasSource::Physics2D)
            {
                if (auto *body = world.getComponent<ECS::Body2DComponent>(e))
                {
                    body->position = transform.position;
                    body->size = transform.size;
                    body->started = false;
                }
            }
            else if (source == CanvasSource::Camera2D)
            {
                if (auto *camera = world.getComponent<ECS::Camera2DComponent>(e))
                    camera->center = transform.position + transform.size * 0.5f - camera->offset;
            }
            else if (source == CanvasSource::UILayout)
            {
                if (auto *uil = world.getComponent<ECS::UILayoutComponent>(e))
                {
                    const Math::Vec2 delta = transform.position - Math::Vec2(uil->rect.x, uil->rect.y);
                    uil->offset += delta;
                    uil->size = {std::max(8.0f, transform.size.x), std::max(8.0f, transform.size.y)};
                }
            }
            else if (source == CanvasSource::Video)
                writeMedia(world.getComponent<ECS::VideoComponent>(e));
            else if (source == CanvasSource::Sprite)
                writeMedia(world.getComponent<ECS::SpriteAnimationComponent>(e));
            else if (auto *m = metaOf(world, e))
            {
                m->canvas_pos = transform.position;
                m->canvas_rot_deg = transform.rotation_degrees;
                m->canvas_size = transform.size;
            }
        }

        EditorNodeKind inferNodeKindFromComponents(const ECS::World &world, ECS::Entity e)
        {
            if (world.hasComponent<ECS::TileMapComponent>(e)) return EditorNodeKind::TileMap;
            if (world.hasComponent<ECS::Body2DComponent>(e)) return EditorNodeKind::Physics2D;
            if (world.hasComponent<ECS::Camera2DComponent>(e)) return EditorNodeKind::Camera2D;
            if (world.hasComponent<ECS::UIWidgetComponent>(e)) return EditorNodeKind::UIWidget;
            if (world.hasComponent<ECS::UILayoutComponent>(e)) return EditorNodeKind::UILayout;
            if (const auto *txt = world.getComponent<ECS::TextComponent>(e))
            {
                if (txt->screen_space) return EditorNodeKind::Label2D;
            }
            if (world.hasComponent<ECS::AudioStreamPlayer2DComponent>(e))
                return EditorNodeKind::AudioStreamPlayer2D;
            if (world.hasComponent<ECS::ParticleEmitterComponent>(e))
                return EditorNodeKind::ParticleEmitter3D;
            if (world.hasComponent<ECS::TrailRendererComponent>(e))
                return EditorNodeKind::TrailRenderer3D;
            if (world.hasComponent<ECS::CameraComponent>(e))
                return EditorNodeKind::Camera3D;
            if (const auto *light = world.getComponent<ECS::LightComponent>(e))
            {
                if (light->type == ECS::LightType::Point) return EditorNodeKind::OmniLight3D;
                if (light->type == ECS::LightType::Spot) return EditorNodeKind::SpotLight3D;
                return EditorNodeKind::DirectionalLight3D;
            }
            if (world.hasComponent<ECS::EnvironmentComponent>(e))
                return EditorNodeKind::WorldEnvironment;
            if (world.hasComponent<ECS::AudioStreamPlayer3DComponent>(e))
                return EditorNodeKind::AudioStreamPlayer3D;
            if (world.hasComponent<ECS::AudioListener3DComponent>(e))
                return EditorNodeKind::AudioListener3D;
            if (world.hasComponent<ECS::MeshComponent>(e))
                return EditorNodeKind::MeshInstance3D;
            if (world.hasComponent<ECS::TextComponent>(e))
                return EditorNodeKind::Label3D;
            if (world.hasComponent<ECS::RigidBodyComponent>(e))
                return EditorNodeKind::RigidBody3D;
            // A screen overlay on a 3D host must not take away its 3D tools.
            const auto *sp = world.getComponent<ECS::SpriteAnimationComponent>(e);
            const auto *vid = world.getComponent<ECS::VideoComponent>(e);
            if ((sp && sp->screen_space) || (vid && vid->screen_space))
                return EditorNodeKind::Sprite2D;
            return EditorNodeKind::Node3D;
        }

        void ensureWorldEditorMeta(ECS::World &world, UidGenerator &uids)
        {
            for (ECS::Entity e : world.entities())
            {
                if (!world.isAlive(e)) continue;
                if (!world.hasComponent<ECS::TransformComponent>(e))
                    world.addComponent<ECS::TransformComponent>(e);

                EditorMetaComponent *meta = world.getComponent<EditorMetaComponent>(e);
                if (!meta)
                {
                    EditorMetaComponent created;
                    created.uid = uids.next();
                    created.kind = inferNodeKindFromComponents(world, e);
                    if (const auto *mesh = world.getComponent<ECS::MeshComponent>(e))
                        created.visible = mesh->visible;
                    if (created.kind == EditorNodeKind::Label2D)
                    {
                        if (const auto *txt = world.getComponent<ECS::TextComponent>(e))
                        {
                            created.canvas_pos = Math::Vec2(txt->offset.x, txt->offset.y);
                            created.canvas_text = txt->text;
                            created.canvas_font_size = txt->size;
                            created.canvas_color = txt->color;
                        }
                    }
                    world.addComponent<EditorMetaComponent>(e, created);
                }
                else
                {
                    if (meta->uid == 0) meta->uid = uids.next();
                    else uids.bumpAtLeast(meta->uid);
                }
            }
            syncAllVisibility(world);
        }

        ECS::Entity findEntityByUid(const ECS::World &world, uint64_t uid)
        {
            if (uid == 0) return ECS::nullEntity();
            for (ECS::Entity e : world.entities())
            {
                const auto *m = world.getComponent<EditorMetaComponent>(e);
                if (m && !m->hidden_internal && m->uid == uid) return e;
            }
            return ECS::nullEntity();
        }

        uint64_t uidOf(const ECS::World &world, ECS::Entity e)
        {
            const auto *m = metaOf(world, e);
            return m ? m->uid : 0;
        }

        EditorMetaComponent *metaOf(ECS::World &world, ECS::Entity e)
        {
            if (!e.valid() || !world.isAlive(e)) return nullptr;
            return world.getComponent<EditorMetaComponent>(e);
        }

        const EditorMetaComponent *metaOf(const ECS::World &world, ECS::Entity e)
        {
            if (!e.valid() || !world.isAlive(e)) return nullptr;
            return world.getComponent<EditorMetaComponent>(e);
        }

        bool isAuthoredNode(const ECS::World &world, ECS::Entity e)
        {
            const auto *m = metaOf(world, e);
            return m != nullptr && !m->hidden_internal;
        }

        bool isVisibleInTree(const ECS::World &world, ECS::Entity e)
        {
            ECS::Entity cur = e;
            size_t remaining = world.entityCount();
            while (cur.valid() && world.isAlive(cur))
            {
                if (remaining-- == 0) return false;
                if (const auto *m = world.getComponent<EditorMetaComponent>(cur))
                {
                    if (!m->visible) return false;
                }
                cur = world.parentOf(cur);
            }
            return true;
        }

        void syncVisibilityRecursive(ECS::World &world, ECS::Entity root)
        {
            if (!root.valid() || !world.isAlive(root)) return;
            const bool vis = isVisibleInTree(world, root);
            if (auto *mesh = world.getComponent<ECS::MeshComponent>(root)) mesh->visible = vis;
            if (auto *light = world.getComponent<ECS::LightComponent>(root)) light->active = vis;
            if (auto *pe = world.getComponent<ECS::ParticleEmitterComponent>(root)) pe->enabled = vis;
            if (auto *txt = world.getComponent<ECS::TextComponent>(root)) txt->visible = vis;
            if (auto *sp = world.getComponent<ECS::SpriteAnimationComponent>(root)) sp->tree_visible = vis;
            if (auto *vid = world.getComponent<ECS::VideoComponent>(root)) vid->tree_visible = vis;
            if (auto *capture = world.getComponent<ECS::CameraCaptureComponent>(root)) capture->tree_visible = vis;
            if (auto *t = world.getComponent<ECS::Terrain3DComponent>(root)) t->tree_visible = vis;
            if (auto *m = world.getComponent<ECS::TileMapComponent>(root)) m->tree_visible = vis;
            if (auto *b = world.getComponent<ECS::Body2DComponent>(root)) b->tree_visible = vis;
            if (auto *c = world.getComponent<ECS::Camera2DComponent>(root)) c->tree_visible = vis;
            if (auto *u = world.getComponent<ECS::UILayoutComponent>(root)) u->tree_visible = vis;

            for (ECS::Entity child : world.childrenOf(root))
                syncVisibilityRecursive(world, child);
        }

        void syncAllVisibility(ECS::World &world)
        {
            for (ECS::Entity e : world.entities())
            {
                if (!world.parentOf(e).valid())
                    syncVisibilityRecursive(world, e);
            }
        }

        bool wouldCreateCycle(const ECS::World &world, ECS::Entity node, ECS::Entity candidate_parent)
        {
            if (!candidate_parent.valid()) return false;
            if (node == candidate_parent) return true;
            ECS::Entity cur = candidate_parent;
            int guard = 0;
            while (cur.valid() && guard++ < 512)
            {
                if (cur == node) return true;
                cur = world.parentOf(cur);
            }
            return false;
        }

        static Math::Mat4 computeEntityWorldMatrixImpl(const ECS::World &world, ECS::Entity e, uint64_t &revision)
        {
            revision = 0;
            if (!e.valid() || !world.isAlive(e)) return Math::Mat4::identity();
            const ECS::Entity p = world.parentOf(e);
            uint64_t parent_revision = 0;
            const auto parent_world = p.valid() ? computeEntityWorldMatrixImpl(world, p, parent_revision)
                                                : Math::Mat4::identity();
            const auto *t = world.getComponent<ECS::TransformComponent>(e);
            if (!t) return parent_world;
            // An edit (or a grouping node without a Transform) invalidates the cached chain below it.
            if ((!p.valid() || parent_revision != 0) && t->worldMatrixCurrent(p.id, parent_revision))
            {
                revision = t->world_revision;
                return t->world_matrix;
            }
            const auto local = t->local_dirty ? Math::Mat4::compose(t->position, t->rotation, t->scale) : t->local_matrix;
            return p.valid() ? parent_world * local : local;
        }

        Math::Mat4 computeEntityWorldMatrix(const ECS::World &world, ECS::Entity e)
        {
            uint64_t revision;
            return computeEntityWorldMatrixImpl(world, e, revision);
        }

        void decomposeTRS(const Math::Mat4 &m, Math::Vec3 &pos, Math::Quat &rot, Math::Vec3 &scale)
        {
            pos = m.translation();
            Math::Vec3 cx = m.xAxis();
            Math::Vec3 cy = m.yAxis();
            Math::Vec3 cz = m.zAxis();

            float sx = Math::length(cx);
            float sy = Math::length(cy);
            float sz = Math::length(cz);

            // Detect reflection (negative determinant)
            const float det = Math::dot(cx, Math::cross(cy, cz));
            if (det < 0.0f) sx = -sx;

            scale = Math::Vec3(
                std::fabs(sx) > 1e-6f ? sx : 1e-4f,
                std::fabs(sy) > 1e-6f ? sy : 1e-4f,
                std::fabs(sz) > 1e-6f ? sz : 1e-4f);

            Math::Mat4 rot_mat = Math::Mat4::identity();
            const Math::Vec3 nx = cx * (1.0f / scale.x);
            const Math::Vec3 ny = cy * (1.0f / scale.y);
            const Math::Vec3 nz = cz * (1.0f / scale.z);
            rot_mat.m[0] = nx.x; rot_mat.m[1] = nx.y; rot_mat.m[2] = nx.z;
            rot_mat.m[4] = ny.x; rot_mat.m[5] = ny.y; rot_mat.m[6] = ny.z;
            rot_mat.m[8] = nz.x; rot_mat.m[9] = nz.y; rot_mat.m[10] = nz.z;

            // Convert orthonormal 3x3 to quaternion (Shepperd's method)
            const float trace = nx.x + ny.y + nz.z;
            if (trace > 0.0f)
            {
                const float s = std::sqrt(trace + 1.0f) * 2.0f;
                rot = Math::Quat((ny.z - nz.y) / s, (nz.x - nx.z) / s, (nx.y - ny.x) / s, 0.25f * s);
            }
            else if (nx.x > ny.y && nx.x > nz.z)
            {
                const float s = std::sqrt(1.0f + nx.x - ny.y - nz.z) * 2.0f;
                rot = Math::Quat(0.25f * s, (ny.x + nx.y) / s, (nz.x + nx.z) / s, (ny.z - nz.y) / s);
            }
            else if (ny.y > nz.z)
            {
                const float s = std::sqrt(1.0f + ny.y - nx.x - nz.z) * 2.0f;
                rot = Math::Quat((ny.x + nx.y) / s, 0.25f * s, (nz.y + ny.z) / s, (nz.x - nx.z) / s);
            }
            else
            {
                const float s = std::sqrt(1.0f + nz.z - nx.x - ny.y) * 2.0f;
                rot = Math::Quat((nz.x + nx.z) / s, (nz.y + ny.z) / s, 0.25f * s, (nx.y - ny.x) / s);
            }
            rot = rot.normalized();
        }

        void setEntityWorldTRS(ECS::World &world, ECS::Entity e,
                               const Math::Vec3 &world_pos,
                               const Math::Quat &world_rot,
                               const Math::Vec3 &world_scale)
        {
            auto *t = world.getComponent<ECS::TransformComponent>(e);
            if (!t) return;
            const ECS::Entity parent = world.parentOf(e);
            if (!parent.valid() || !world.isAlive(parent))
            {
                t->position = world_pos;
                t->rotation = world_rot.normalized();
                t->scale = world_scale;
                t->local_dirty = true;
                t->refreshLocalMatrix();
                t->world_matrix = t->local_matrix;
                t->world_dirty = false;
                return;
            }
            const Math::Mat4 parent_world = computeEntityWorldMatrix(world, parent);
            const Math::Mat4 desired_world = Math::Mat4::compose(world_pos, world_rot.normalized(), world_scale);
            const Math::Mat4 local = parent_world.inversed() * desired_world;
            decomposeTRS(local, t->position, t->rotation, t->scale);
            t->local_dirty = true;
            t->refreshLocalMatrix();
            t->world_matrix = parent_world * t->local_matrix;
            t->world_dirty = false;
        }

        std::string makeUniqueEntityName(const ECS::World &world, const std::string &base_name, ECS::Entity ignore_self)
        {
            const std::string stem = base_name.empty() ? "Node" : base_name;
            auto taken = [&](const std::string &candidate) {
                for (ECS::Entity e : world.entities())
                {
                    if (e == ignore_self) continue;
                    if (world.entityName(e) == candidate) return true;
                }
                return false;
            };
            if (!taken(stem)) return stem;
            for (int idx = 2; idx < 10000; ++idx)
            {
                const std::string candidate = stem + "_" + std::to_string(idx);
                if (!taken(candidate)) return candidate;
            }
            return stem + "_x";
        }

    } // namespace Editor
} // namespace Genesis
