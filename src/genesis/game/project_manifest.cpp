/*
 * Genesis Render - standardized game project manifest implementation
 */
#include "game/project_manifest.hpp"
#include "resource/resource_types.hpp"

#include "external/json.hpp"

#include <filesystem>
#include <fstream>

namespace Genesis
{
    namespace Game
    {
        using Json = nlohmann::json;

        namespace
        {
            std::string resolveRelative(const std::string &base, const std::string &rel)
            {
                if (rel.empty()) return {};
                const std::filesystem::path p(rel);
                if (p.is_absolute()) return rel;
                if (base.empty()) return rel;
                return (std::filesystem::path(base) / p).lexically_normal().string();
            }

            bool isKnownArchetype(const std::string &a)
            {
                return a == "custom" || a == "2d_platformer" || a == "2d_top_down" || a == "2d_ui_card" ||
                       a == "2d_arcade" || a == "2d_memory" || a == "2d_reflex" ||
                       a == "3d_physics_arcade" || a == "3d_character_action" ||
                       a == "vision_audio_interactive";
            }
        } // namespace

        std::string ProjectManifest::resolvedAssetRoot() const
        {
            return resolveRelative(project_dir, asset_root.empty() ? "." : asset_root);
        }

        std::string ProjectManifest::resolvedEntryScene() const
        {
            return resolveRelative(resolvedAssetRoot(), entry_scene);
        }

        std::string ProjectManifest::resolvedAudioBusLayout() const
        {
            if (audio_bus_layout.empty()) return {};
            return resolveRelative(resolvedAssetRoot(), audio_bus_layout);
        }

        bool ProjectManifest::loadFromPath(const std::string &dir_or_manifest, ProjectManifest &out,
                                           std::string *error)
        {
            std::error_code ec;
            std::filesystem::path p(dir_or_manifest);
            if (std::filesystem::is_directory(p, ec))
                p /= "genesis.project.json";
            return loadFromFile(p.string(), out, error);
        }

        bool ProjectManifest::loadFromFile(const std::string &manifest_path, ProjectManifest &out,
                                           std::string *error)
        {
            std::string text;
            if (!ResourceIO::readFileText(manifest_path, text))
            {
                if (error) *error = "cannot read project manifest: " + manifest_path;
                return false;
            }

            Json doc;
            try
            {
                doc = Json::parse(text);
            }
            catch (const std::exception &ex)
            {
                if (error) *error = std::string("invalid JSON in project manifest: ") + ex.what();
                return false;
            }
            if (!doc.is_object())
            {
                if (error) *error = "project manifest root must be a JSON object";
                return false;
            }

            ProjectManifest m;
            const std::filesystem::path mp(manifest_path);
            m.project_dir = mp.has_parent_path() ? mp.parent_path().string() : std::string(".");
            m.schema_version = doc.value("schema_version", 1u);
            m.name = doc.value("name", m.name);
            m.version = doc.value("version", m.version);
            m.archetype = doc.value("archetype", m.archetype);
            m.entry_scene = doc.value("entry_scene", m.entry_scene);
            m.asset_root = doc.value("asset_root", m.asset_root);
            m.script_language = doc.value("script_language", m.script_language);
            m.audio_bus_layout = doc.value("audio_bus_layout", std::string());
            m.storage_namespace = doc.value("storage_namespace", std::string());

            if (doc.contains("scenes") && doc["scenes"].is_object())
            {
                for (auto it = doc["scenes"].begin(); it != doc["scenes"].end(); ++it)
                {
                    if (it.value().is_string()) m.scenes[it.key()] = it.value().get<std::string>();
                }
            }

            if (doc.contains("window") && doc["window"].is_object())
            {
                const Json &w = doc["window"];
                m.window_width = w.value("width", m.window_width);
                m.window_height = w.value("height", m.window_height);
                m.window_title = w.value("title", std::string());
            }
            if (m.window_title.empty()) m.window_title = m.name;

            if (doc.contains("input_actions") && doc["input_actions"].is_object())
            {
                for (auto it = doc["input_actions"].begin(); it != doc["input_actions"].end(); ++it)
                {
                    if (!it.value().is_array()) continue;
                    std::vector<std::string> keys;
                    for (const auto &k : it.value())
                        if (k.is_string()) keys.push_back(k.get<std::string>());
                    m.input_actions[it.key()] = std::move(keys);
                }
            }

            if (doc.contains("playtest") && doc["playtest"].is_object())
            {
                const Json &pt = doc["playtest"];
                m.playtest_fixed_dt = pt.value("fixed_dt", m.playtest_fixed_dt);
                m.playtest_seed = pt.value("seed", m.playtest_seed);
            }

            out = std::move(m);
            return true;
        }

        bool ProjectManifest::validate(const ProjectManifest &manifest, std::vector<std::string> &errors,
                                       std::vector<std::string> *warnings)
        {
            const size_t initial_errors = errors.size();
            if (manifest.schema_version != 1)
                errors.push_back("unsupported schema_version (expected 1)");
            if (manifest.name.empty())
                errors.push_back("manifest 'name' must not be empty");
            if (manifest.entry_scene.empty())
                errors.push_back("manifest 'entry_scene' must not be empty");
            if (manifest.script_language != "lua" && manifest.script_language != "js")
                errors.push_back("manifest 'script_language' must be 'lua' or 'js'");
            if (manifest.window_width < 64 || manifest.window_height < 64)
                errors.push_back("manifest window dimensions must be >= 64x64");
            if (manifest.playtest_fixed_dt <= 0.0f || manifest.playtest_fixed_dt > 0.25f)
                errors.push_back("manifest playtest.fixed_dt must be in (0, 0.25]");

            const std::string root = manifest.resolvedAssetRoot();
            std::error_code ec;
            if (!std::filesystem::is_directory(root, ec))
                errors.push_back("resolved asset_root directory does not exist: " + root);

            const std::string entry = manifest.resolvedEntryScene();
            if (!entry.empty() && !ResourceIO::fileExists(entry))
                errors.push_back("entry_scene file does not exist: " + entry);

            for (const auto &kv : manifest.scenes)
            {
                const std::string full = resolveRelative(root, kv.second);
                if (!ResourceIO::fileExists(full))
                    errors.push_back("scene '" + kv.first + "' file does not exist: " + full);
            }

            if (!manifest.audio_bus_layout.empty())
            {
                const std::string bus = manifest.resolvedAudioBusLayout();
                if (!ResourceIO::fileExists(bus))
                    errors.push_back("audio_bus_layout file does not exist: " + bus);
            }

            if (warnings && !isKnownArchetype(manifest.archetype))
                warnings->push_back("unknown archetype '" + manifest.archetype + "' (will be treated as custom)");

            return errors.size() == initial_errors;
        }

        bool ProjectManifest::saveToFile(const std::string &manifest_path, std::string *error) const
        {
            Json doc;
            doc["schema_version"] = schema_version;
            doc["name"] = name;
            doc["version"] = version;
            doc["archetype"] = archetype;
            doc["entry_scene"] = entry_scene;
            doc["asset_root"] = asset_root;
            doc["script_language"] = script_language;
            if (!audio_bus_layout.empty()) doc["audio_bus_layout"] = audio_bus_layout;
            if (!storage_namespace.empty()) doc["storage_namespace"] = storage_namespace;
            if (!scenes.empty()) doc["scenes"] = scenes;
            doc["window"] = Json{{"width", window_width}, {"height", window_height},
                                 {"title", window_title.empty() ? name : window_title}};
            if (!input_actions.empty()) doc["input_actions"] = input_actions;
            doc["playtest"] = Json{{"fixed_dt", playtest_fixed_dt}, {"seed", playtest_seed}};

            std::error_code ec;
            const std::filesystem::path p(manifest_path);
            if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
            std::ofstream ofs(manifest_path, std::ios::binary | std::ios::trunc);
            if (!ofs)
            {
                if (error) *error = "cannot write project manifest: " + manifest_path;
                return false;
            }
            const std::string payload = doc.dump(2) + "\n";
            ofs.write(payload.data(), (std::streamsize)payload.size());
            return ofs.good();
        }
    } // namespace Game
} // namespace Genesis
