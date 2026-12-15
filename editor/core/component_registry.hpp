/*
 * Genesis Render Editor - Dynamic ECS Component Registry & Mesh/Material helpers
 *
 * Exposes every built-in Genesis ECS component (Rendering, Lighting, Camera,
 * VFX, Physics, Audio, 2D/Animation, Scripting, Metadata) uniformly so:
 *   1. ANY node (even an empty Node3D) can dynamically add any combination of
 *      components via Inspector's "+ Add Component" popup;
 *   2. EVERY non-Transform component header has a direct "[X]" remove button
 *      backed by lossless component-level Undo/Redo;
 *   3. Primitives have editable material instances. Imported meshes keep
 *      their model's per-submesh bindings until explicitly overridden.
 */
#ifndef __GENESIS_EDITOR_CORE_COMPONENT_REGISTRY_HPP__
#define __GENESIS_EDITOR_CORE_COMPONENT_REGISTRY_HPP__

#include "ecs/components.hpp"
#include "engine/engine.hpp"
#include "json.hpp"
#include "renderer/material.hpp"

#include <functional>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Editor
    {
        struct ComponentDescriptor
        {
            std::string id;           // Stable identifier, e.g. "mesh", "rigidbody"
            std::string display_name; // UI title, e.g. "MeshInstance3D", "RigidBody3D"
            std::string category;     // Menu grouping, e.g. "Rendering", "Physics", "Audio"
            std::string description;  // Tooltip description

            std::function<bool(const Engine &, ECS::Entity)> has;
            std::function<void(Engine &, ECS::Entity)> add_default;
            std::function<void(Engine &, ECS::Entity)> remove;
            std::function<nlohmann::json(const Engine &, ECS::Entity)> capture_json;
            std::function<void(Engine &, ECS::Entity, const nlohmann::json &)> restore_json;
        };

        const std::vector<ComponentDescriptor> &allComponentDescriptors();
        const ComponentDescriptor *findComponentDescriptor(const std::string &id);

        // Only authorable fields are exposed to commands. Component snapshots
        // may also contain runtime handles and are never accepted as patches.
        struct EditorProperty
        {
            std::string path;
            nlohmann::json schema;
            std::function<nlohmann::json(const ECS::World &, ECS::Entity)> read;
            std::function<void(ECS::World &, ECS::Entity, const nlohmann::json &)> write;
        };
        const std::vector<EditorProperty> &editorProperties();
        const EditorProperty *findEditorProperty(const Engine &, ECS::Entity, const std::string &path);

        // ---- Dedicated material & procedural/imported mesh helpers ----------
        bool usesModelMaterials(const ECS::MeshComponent &mesh);
        Render::MaterialPtr activeEntityMaterial(Engine &engine, ECS::Entity e, int32_t *out_index = nullptr);
        Render::MaterialPtr assignEntityMaterial(Engine &engine, ECS::Entity e, int32_t material_index);
        Render::MaterialPtr makeEntityMaterialUnique(Engine &engine, ECS::Entity e, const std::string &preferred_name = "");

        // Rebuilds `e`'s MeshComponent as one of the 6 primitives
        // ("sphere" | "box" | "plane" | "torus" | "cylinder" | "capsule")
        // while preserving its existing material override (or creating a unique one).
        bool setEntityPrimitiveMesh(Engine &engine, ECS::Entity e, const std::string &kind,
                                    float size = 1.0f, int detail = 32);

        // Loads an imported 3D model via `engine.assets()` / `Reflect::loadMeshAsset`
        // onto `e`, optionally retaining an explicit material override.
        bool setEntityModelMesh(Engine &engine, ECS::Entity e, const std::string &model_path,
                                bool preserve_override = false);

        // Cleanly unbinds GPU mesh bindings and removes `MeshComponent`.
        void removeEntityMesh(Engine &engine, ECS::Entity e);

    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_CORE_COMPONENT_REGISTRY_HPP__ */
