#pragma once

#include "ecs/ecs.hpp"
#include "external/json.hpp"

#include <string>
#include <vector>

namespace Genesis
{
    class Engine;
}

namespace Genesis::ECS
{
    // Attached to the root entity of a linked Prefab instance.
    struct PrefabInstanceComponent
    {
        static constexpr const char *kComponentName = "PrefabInstance";
        std::string source; // Relative asset path, e.g. "prefabs/stat_card.prefab.json"
        nlohmann::json overrides = nlohmann::json::object();
    };

    // Runtime-only ownership tag placed on entities spawned from an ancestor Prefab.
    // Never serialized; allows Scene::saveToText to omit prefab-owned children and
    // match per-member overrides deterministically across multiple instances.
    struct PrefabMemberComponent
    {
        static constexpr const char *kComponentName = "PrefabMember";
        EntityId owner_root = kInvalidEntityId;
        std::string local_path; // Relative path from owner_root (e.g. "Title", "Header/Icon")
    };
}

namespace Genesis::Scene
{
    struct PrefabResult
    {
        bool ok = false;
        ECS::Entity root = ECS::nullEntity();
        std::vector<ECS::Entity> entities;
        std::string error;
    };

    // Deep-merges `patch` into `base` (objects recurse; arrays/scalars replace).
    void mergeJsonPatch(nlohmann::json &base, const nlohmann::json &patch);
    // Computes minimal object diff such that mergeJsonPatch(base, diff) == live.
    nlohmann::json diffJsonPatch(const nlohmann::json &base, const nlohmann::json &live);

    bool isOwnedByActivePrefab(const ECS::World &world, ECS::Entity entity);
    ECS::Entity findPrefabMember(const ECS::World &world, ECS::Entity root, const std::string &local_path);

    nlohmann::json serializePrefabToJson(Engine &engine, ECS::Entity root, const std::string &asset_root,
                                         const std::string &prefab_name = "");
    std::string serializePrefabToText(Engine &engine, ECS::Entity root, const std::string &asset_root,
                                      const std::string &prefab_name = "", int indent = 2);
    bool savePrefabToFile(Engine &engine, ECS::Entity root, const std::string &prefab_path,
                          const std::string &asset_root, const std::string &prefab_name = "",
                          std::string *error = nullptr);

    PrefabResult instantiatePrefabFromText(Engine &engine, const std::string &json_text,
                                           const std::string &source_rel_path, const std::string &asset_root,
                                           ECS::Entity parent = ECS::nullEntity(),
                                           const std::string &instance_name = "",
                                           const nlohmann::json &overrides = nlohmann::json::object(),
                                           int depth = 0, std::vector<std::string> *active_stack = nullptr);
    PrefabResult instantiatePrefabFromFile(Engine &engine, const std::string &prefab_path,
                                           const std::string &asset_root,
                                           ECS::Entity parent = ECS::nullEntity(),
                                           const std::string &instance_name = "",
                                           const nlohmann::json &overrides = nlohmann::json::object(),
                                           int depth = 0, std::vector<std::string> *active_stack = nullptr);

    // Computes live per-member overrides relative to the source `.prefab.json`.
    nlohmann::json computePrefabOverrides(Engine &engine, ECS::Entity root, const std::string &asset_root);
    // Writes the instance's current hierarchy back to its source `.prefab.json` and syncs sibling instances.
    bool applyInstanceToPrefab(Engine &engine, ECS::Entity root, const std::string &asset_root,
                               std::string *error = nullptr);
    // Discards overrides and rebuilds the instance from its source `.prefab.json`.
    bool revertInstanceFromPrefab(Engine &engine, ECS::Entity &root, const std::string &asset_root,
                                  std::string *error = nullptr);
    // Re-instantiates all instances of `source_rel_path` in the world while keeping each instance's overrides.
    size_t reloadPrefabInstances(Engine &engine, const std::string &source_rel_path, const std::string &asset_root,
                                 ECS::Entity skip_root = ECS::nullEntity());
    // Converts a linked Prefab instance into ordinary independent scene entities.
    bool unpackPrefab(ECS::World &world, ECS::Entity root);
}
