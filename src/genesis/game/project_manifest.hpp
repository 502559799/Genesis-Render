/*
 * Genesis Render - standardized game project manifest (`genesis.project.json`)
 *
 * Schema v1 defines a deterministic, AI-authorable and offline-validatable
 * game project contract: entry scene, scene registry, asset root, scripting
 * language, window config, audio bus layout, input action map and playtest
 * defaults.
 */
#ifndef __GENESIS_PROJECT_MANIFEST_HPP__
#define __GENESIS_PROJECT_MANIFEST_HPP__

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Game
    {
        struct ProjectManifest
        {
            uint32_t schema_version = 1;
            std::string name = "Untitled Genesis Game";
            std::string version = "0.1.0";
            std::string archetype = "custom";
            std::string entry_scene = "scenes/main.scene.json";
            std::map<std::string, std::string> scenes;
            std::string asset_root = ".";
            std::string script_language = "lua"; // "lua" | "js"
            std::string audio_bus_layout;
            std::string storage_namespace;

            uint32_t window_width = 1280;
            uint32_t window_height = 720;
            std::string window_title;

            std::map<std::string, std::vector<std::string>> input_actions;

            float playtest_fixed_dt = 1.0f / 60.0f;
            uint32_t playtest_seed = 42;

            // Resolved directory containing `genesis.project.json` (not serialized)
            std::string project_dir;

            std::string resolvedAssetRoot() const;
            std::string resolvedEntryScene() const;
            std::string resolvedAudioBusLayout() const;

            static bool loadFromFile(const std::string &manifest_path, ProjectManifest &out,
                                     std::string *error = nullptr);
            static bool loadFromPath(const std::string &dir_or_manifest, ProjectManifest &out,
                                     std::string *error = nullptr);
            static bool validate(const ProjectManifest &manifest, std::vector<std::string> &errors,
                                 std::vector<std::string> *warnings = nullptr);
            bool saveToFile(const std::string &manifest_path, std::string *error = nullptr) const;
        };
    } // namespace Game
} // namespace Genesis

#endif /* __GENESIS_PROJECT_MANIFEST_HPP__ */
