/*
 * Genesis Render Editor - Node metadata, hierarchy visibility & world-space math
 *
 * Modeled on Godot 4's Node3D / CanvasItem metadata model while remaining a
 * pure ECS component outside `src/genesis/`.  Every authored entity carries
 * `EditorMetaComponent` so stable UIDs survive structural undo/redo and scene
 * reloads, while the actual spatial/rendering/physics/audio data stays in the
 * engine's native ECS components.
 */
#ifndef __GENESIS_EDITOR_CORE_META_HPP__
#define __GENESIS_EDITOR_CORE_META_HPP__

#include "ecs/components.hpp"
#include "engine/engine.hpp"
#include "foundation_layer/math/math.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Editor
    {
        enum class EditorNodeKind : uint32_t
        {
            // 3D Spatial Nodes
            Node3D = 0,
            MeshInstance3D,
            Camera3D,
            DirectionalLight3D,
            OmniLight3D,
            SpotLight3D,
            ParticleEmitter3D,
            TrailRenderer3D,
            Label3D,
            WorldEnvironment,
            RigidBody3D,
            AudioStreamPlayer3D,
            AudioListener3D,

            // 2D CanvasItem Nodes
            Node2D,
            Sprite2D,
            ColorRect2D,
            Label2D,
            AudioStreamPlayer2D,
            TileMap,
            Camera2D,
            Physics2D,
            UILayout,
            UIWidget,

            Count
        };

        const char *nodeKindName(EditorNodeKind kind);
        const char *nodeKindCategory(EditorNodeKind kind);
        const char *nodeKindDescription(EditorNodeKind kind);
        EditorNodeKind nodeKindFromName(const std::string &name);
        bool isNodeKind3D(EditorNodeKind kind);
        bool isNodeKind2D(EditorNodeKind kind);

        // Parametric orbit / bob / spin motion authored visually in Inspector
        // and compiled into a standalone runtime Lua script on export.
        struct EditorMotionConfig
        {
            bool enabled = false;
            Math::Vec3 center = Math::Vec3(0.0f);
            float radius_x = 0.8f;
            float radius_z = 0.0f;
            float angular_speed = 1.2f;
            float phase = 0.0f;
            float bob_amplitude = 0.2f;
            float bob_speed = 1.7f;
            float bob_phase = 0.0f;
            float yaw_deg_per_sec = 0.0f;
        };

        struct EditorMetaComponent
        {
            static constexpr const char *kComponentName = "EditorMeta";

            uint64_t uid = 0;
            EditorNodeKind kind = EditorNodeKind::Node3D;
            bool visible = true;
            bool locked = false;
            bool expanded = true;
            bool hidden_internal = false; // e.g. transient editor-only helper

            // Plain CanvasItems only. Media use their ECS component directly.
            Math::Vec2 canvas_pos = Math::Vec2(160.0f, 120.0f);
            float canvas_rot_deg = 0.0f;
            Math::Vec2 canvas_scale = Math::Vec2(1.0f, 1.0f);
            Math::Vec2 canvas_size = Math::Vec2(140.0f, 80.0f);
            Math::Color canvas_color = Math::Color(0.24f, 0.58f, 0.94f, 0.92f);
            std::string canvas_text = "HUD Label";
            std::string canvas_texture;
            float canvas_font_size = 22.0f;
            int32_t z_index = 0;
            int tile_brush = 1; // Editor tool state, never serialized.

            // ---- Parametric runtime motion --------------------------------
            EditorMotionConfig motion;
        };

        // Frame-local projection for drawing and picking; never stored on a node.
        enum class CanvasSource { CanvasItem, Sprite, Video, TileMap, Camera2D, Physics2D, UILayout };

        struct CanvasTransform2D
        {
            Math::Vec2 position;
            Math::Vec2 size; // media author width only; height comes from the submitted frame
            float rotation_degrees = 0.0f;
        };

        struct CanvasItem2D
        {
            CanvasSource source = CanvasSource::CanvasItem;
            CanvasTransform2D transform;
            Math::Vec2 scale{1.0f, 1.0f};
            Math::Color tint;
            int32_t z_index = 0;

            Math::Vec2 extent(float aspect) const;
        };

        bool readCanvasItem2D(const ECS::World &world, ECS::Entity e, CanvasItem2D &out,
                              CanvasSource requested = CanvasSource::CanvasItem, Math::Vec2 design_size = {1280, 720});
        void setCanvasTransform2D(ECS::World &world, ECS::Entity e, CanvasSource source,
                                  const CanvasTransform2D &transform);

        class UidGenerator
        {
        public:
            uint64_t next() { return ++counter_; }
            uint64_t current() const { return counter_; }
            void reset(uint64_t value = 0) { counter_ = value; }
            void bumpAtLeast(uint64_t used_uid)
            {
                if (used_uid > counter_) counter_ = used_uid;
            }

        private:
            uint64_t counter_ = 0;
        };

        // Ensures every non-internal entity in `world` has an `EditorMetaComponent`
        // with a unique UID, inferring `EditorNodeKind` from its attached ECS components.
        void ensureWorldEditorMeta(ECS::World &world, UidGenerator &uids);
        EditorNodeKind inferNodeKindFromComponents(const ECS::World &world, ECS::Entity e);

        ECS::Entity findEntityByUid(const ECS::World &world, uint64_t uid);
        uint64_t uidOf(const ECS::World &world, ECS::Entity e);
        EditorMetaComponent *metaOf(ECS::World &world, ECS::Entity e);
        const EditorMetaComponent *metaOf(const ECS::World &world, ECS::Entity e);
        bool isAuthoredNode(const ECS::World &world, ECS::Entity e);

        // Godot-like `is_visible_in_tree()`: false if the node or any ancestor is hidden.
        bool isVisibleInTree(const ECS::World &world, ECS::Entity e);
        void syncVisibilityRecursive(ECS::World &world, ECS::Entity root);
        void syncAllVisibility(ECS::World &world);

        // Hierarchy safety: returns true if `candidate_parent` is `node` or a descendant of `node`.
        bool wouldCreateCycle(const ECS::World &world, ECS::Entity node, ECS::Entity candidate_parent);

        // Exact world-matrix calculation and world->local TRS writeback.
        Math::Mat4 computeEntityWorldMatrix(const ECS::World &world, ECS::Entity e);
        void decomposeTRS(const Math::Mat4 &matrix, Math::Vec3 &pos, Math::Quat &rot, Math::Vec3 &scale);
        void setEntityWorldTRS(ECS::World &world, ECS::Entity e,
                               const Math::Vec3 &world_pos,
                               const Math::Quat &world_rot,
                               const Math::Vec3 &world_scale);

        // Generates a unique entity name inside `world`.
        std::string makeUniqueEntityName(const ECS::World &world, const std::string &base_name,
                                         ECS::Entity ignore_self = ECS::nullEntity());

    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_CORE_META_HPP__ */
