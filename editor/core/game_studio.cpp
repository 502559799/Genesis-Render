#include "editor/core/game_studio.hpp"
#include "assets/asset_types.hpp"
#include "game/project_manifest.hpp"
#include "external/json.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace Genesis::Editor::Studio
{
    namespace fs = std::filesystem;
    using Json = nlohmann::json;

    namespace
    {
        struct File { std::string_view path, source; };
        constexpr File files[] = {
#include "studio_templates.inc"
        };
        const auto catalog = Json::parse(
#include "studio_catalog.inc"
        );

        Json parameters(const Design &d)
        {
            return {{"archetype", d.archetype}, {"theme", d.theme}, {"speed", d.speed},
                    {"difficulty", d.difficulty}, {"points", d.points}};
        }

        Design localPlan(std::string text, Design d, bool locked)
        {
            for (auto &c : text) c = char(std::tolower(static_cast<unsigned char>(c)));
            auto has = [&](std::initializer_list<const char *> keys) {
                for (auto key : keys) if (text.find(key) != std::string::npos) return true;
                return false;
            };
            if (!locked)
            {
                if (has({"记忆", "复现序列", "memory", "echo circuit"})) d.archetype = "2d_memory";
                else if (has({"反应训练", "反应力", "打地鼠", "reflex", "signal rush"})) d.archetype = "2d_reflex";
                else if (has({"躲避", "避开", "弹幕", "dodge", "bullet hell", "top_down"})) d.archetype = "2d_top_down";
                else if (has({"卡牌", "纸牌", "卡组", "card", "deck"})) d.archetype = "2d_ui_card";
                else if (has({"3d", "三维", "立体", "物理", "physics"})) d.archetype = "3d_physics_arcade";
                else if (has({"平台", "横版", "跳跃", "跑酷", "platform", "side-scroller"})) d.archetype = "2d_platformer";
                else if (has({"街机", "收集", "拾取", "arcade", "collect"})) d.archetype = "2d_arcade";
            }
            if (has({"海洋", "深海", "蓝色", "ocean", "blue"})) d.theme = "ocean";
            else if (has({"日落", "夕阳", "暖色", "sunset", "orange"})) d.theme = "sunset";
            else if (has({"森林", "绿色", "forest", "green"})) d.theme = "forest";
            else if (has({"霓虹", "赛博", "neon", "cyber"})) d.theme = "neon";
            if (has({"更快", "快一点", "加速", "快速", "高速", "fast"})) d.speed += .25f;
            else if (has({"更慢", "慢一点", "减速", "慢速", "slow"})) d.speed -= .25f;
            if (has({"更难", "困难", "高难", "加大难度", "hard"})) d.difficulty += .25f;
            else if (has({"简单", "容易", "降低难度", "新手", "easy", "easier"})) d.difficulty -= .25f;

            // Explicit values win over relative changes. Only commit bounded numbers.
            static const std::regex speed(R"((?:速度|speed)\s*(?:[:=]|：)?\s*([0-9]+(?:\.[0-9]+)?)|([0-9]+(?:\.[0-9]+)?)\s*(?:倍速|x speed))");
            static const std::regex difficulty(R"((?:难度|difficulty)\s*(?:[:=]|：)?\s*([0-9]+(?:\.[0-9]+)?))");
            static const std::regex points(R"(([0-9]+)\s*(?:分|points)|(?:points|得分|奖励)\s*(?:[:=]|：)?\s*([0-9]+))");
            auto number = [&](const std::regex &pattern, float fallback, float low, float high) {
                std::smatch m;
                if (std::regex_search(text, m, pattern))
                {
                    std::istringstream input(m[1].matched ? m[1].str() : m[2].str());
                    input.imbue(std::locale::classic());
                    float v;
                    if (input >> v) fallback = v;
                }
                return std::clamp(fallback, low, high);
            };
            d.speed = number(speed, d.speed, .5f, 2.f);
            d.difficulty = number(difficulty, d.difficulty, .5f, 2.f);
            d.points = int(number(points, float(d.points), 1, 100));
            return d;
        }

        constexpr std::string_view header = "-- Genesis Studio v1 ";
        constexpr const char *module = "scripts/lib/studio.lua";
        std::string settings(const Design &d)
        {
            // JSON comment allows reopening a project without evaluating any Lua.
            return std::string(header) + parameters(d).dump() + "\nreturn { speed = " + Json(d.speed).dump() +
                   ", difficulty = " + Json(d.difficulty).dump() + ", points = " + std::to_string(d.points) +
                   ", theme = '" + d.theme + "' }\n";
        }

        void write(const fs::path &path, std::string_view data)
        {
            std::ofstream stream;
            stream.exceptions(std::ios::badbit | std::ios::failbit);
            stream.open(path, std::ios::binary);
            stream.write(data.data(), std::streamsize(data.size()));
            stream.close();
        }

        Json scene(const std::string &name, const Design &design)
        {
            const bool spatial = design.archetype.rfind("3d_", 0) == 0;
            Json camera = {{"name", "MainCamera"}, {"transform", {{"position", {0, 0, 5}}}},
                           {"components", {{"camera", {{"active", true}, {"fov", 50}, {"near", .1}, {"far", 200}}}}}};
            Json controller = {{"name", "GameController"}, {"transform", {{"position", {0, 0, 0}}}},
                               {"components", {{"script", {{"language", "lua"}, {"path", "scripts/main.lua"}}}}}};
            Json entities = Json::array();
            if (spatial)
            {
                camera["transform"] = {{"position", {0, 2.2, 6}}, {"euler", {-15, 0, 0}}};
                controller["name"] = "Hero";
                controller["mesh"] = {{"kind", "box"}, {"size", 1.0}};
                controller["transform"]["position"] = {0, .5, 0};
                entities.push_back({{"name", "Sun"}, {"transform", {{"euler", {-45, -35, 0}}}},
                                    {"components", {{"light", {{"type", "directional"}, {"intensity", 4.5}}}}}});
            }
            entities.push_back(camera);
            entities.push_back(controller);
            return {{"version", 2}, {"name", name}, {"entities", std::move(entities)},
                    {"render", {{"tonemap", "aces"}, {"framegraph", false}, {"skybox", spatial}, {"ibl", spatial},
                                {"shadows", spatial}, {"ssao", false}, {"bloom", false}}}};
        }
    }

    const std::vector<Template> templates = [] {
        std::vector<Template> result;
        for (const auto &item : catalog.at("templates"))
            result.push_back({item.at("id"), item.at("title"), item.at("controls"),
                              item.at("modules").get<std::vector<std::string>>()});
        return result;
    }();

    const std::string &moduleDescription(const std::string &name)
    {
        return catalog.at("modules").at(name).get_ref<const std::string &>();
    }

    bool valid(const Design &d)
    {
        return std::any_of(templates.begin(), templates.end(), [&](auto &t) { return t.id == d.archetype; }) &&
               std::find(themes.begin(), themes.end(), d.theme) != themes.end() &&
               d.speed >= .5f && d.speed <= 2 && d.difficulty >= .5f && d.difficulty <= 2 &&
               d.points >= 1 && d.points <= 100;
    }

    bool parseModelPlan(const std::string &text, Design &out)
    {
        if (text.size() > 4096) return false;
        const auto start = text.find('{'), end = text.rfind('}');
        if (start == std::string::npos || end == std::string::npos || end <= start) return false;
        auto j = Json::parse(text.substr(start, end - start + 1), nullptr, false);
        if (!j.is_object() || j.size() != 5 || !j["archetype"].is_string() || !j["theme"].is_string() ||
            !j["speed"].is_number() || !j["difficulty"].is_number() || !j["points"].is_number_integer() ||
            j["points"].get<double>() < 1 || j["points"].get<double>() > 100) return false;
        Design result{j["archetype"].get<std::string>(), j["theme"].get<std::string>(),
                      j["speed"].get<float>(), j["difficulty"].get<float>(), j["points"].get<int>()};
        if (!valid(result)) return false;
        out = std::move(result);
        return true;
    }

    Proposal propose(const std::string &prompt, const Design &base, bool lock_template)
    {
        auto local = localPlan(prompt, base, lock_template);
        const bool changed = parameters(local) != parameters(base);
        return {local, changed ? "Settings updated. Review them before playing."
                               : "No settings changed. Choose Game Agent for new rules or content.", changed};
    }

    bool create(const std::string &directory, const std::string &title, const Design &d,
                Project &project, std::string &error)
    {
        error.clear();
        if (!valid(d) || directory.find_first_not_of(" \r\n\t") == std::string::npos ||
            title.find_first_not_of(" \r\n\t") == std::string::npos || title.size() > 128)
        {
            error = "Choose a template, a name and a new project folder.";
            return false;
        }
        fs::path root;
        bool created = false;
        try
        {
            root = fs::absolute(directory).lexically_normal();
            if (!fs::create_directories(root))
            {
                error = "Folder already exists. Choose a new folder; existing games are never overwritten.";
                return false;
            }
            created = true;
            fs::create_directories(root / "scenes");
            fs::create_directories(root / "scripts/lib");
            // Persist the ID in both the manifest and the portable script. Equal
            // titles in different folders must not share a leaderboard.
            Game::ProjectManifest manifest;
            manifest.storage_namespace = "studio_" + Assets::hexUid64(Assets::fnv1a64String(root.generic_string()));
            const auto &entry = *std::find_if(templates.begin(), templates.end(),
                                               [&](const auto &t) { return t.id == d.archetype; });
            auto source = [](const std::string &path) -> std::string_view {
                for (const auto &file : files)
                    if (file.path == path) return file.source;
                throw std::runtime_error("Missing template file: " + path);
            };
            write(root / "scripts/main.lua", "storage:setNamespace('" + manifest.storage_namespace +
                                             "')\n" + std::string(source(entry.id + ".lua")));
            for (const auto &name : entry.modules)
                if (name != "studio")
                    write(root / "scripts/lib" / (name + ".lua"), source("lib/" + name + ".lua"));
            if (d.archetype == "2d_platformer")
            {
                // Local Asset Hub output. Never contact a provider or run Python during creation.
                const auto samples = fs::path(GENESIS_ASSET_DIR) / "studio/platformer";
                fs::create_directories(root / "textures");
                fs::create_directories(root / "audio");
                for (const auto *path : {"textures/bg_sky.png", "textures/hero_sheet.png", "textures/coin_sheet.png",
                                         "textures/terrain_7x7.png", "audio/bgm.wav", "audio/coin.wav",
                                         "audio/jump.wav", "audio/victory.wav"})
                    fs::copy_file(samples / path, root / path);
            }
            write(root / module, settings(d));
            manifest.name = manifest.window_title = title;
            manifest.archetype = d.archetype;
            manifest.scenes.emplace("main", manifest.entry_scene);
            manifest.input_actions = {{"action", {"space", "enter"}}, {"left", {"a", "left"}},
                                      {"right", {"d", "right"}}, {"up", {"w", "up"}}, {"down", {"s", "down"}}};
            manifest.window_width = 640;
            manifest.window_height = 360;
            manifest.project_dir = root.string();
            write(root / manifest.entry_scene, scene(title, d).dump(2) + "\n");
            if (!manifest.saveToFile((root / "genesis.project.json").string(), &error))
                throw std::runtime_error(error);
            std::vector<std::string> errors;
            if (!Game::ProjectManifest::validate(manifest, errors)) throw std::runtime_error(errors.front());
            project = {manifest.resolvedEntryScene(), d};
            return true;
        }
        catch (const std::exception &e)
        {
            error = std::string("Cannot create project: ") + e.what();
            std::error_code ec;
            if (created) fs::remove_all(root, ec);
            return false;
        }
    }

    bool read(const std::string &scene, Project &project)
    {
        if (scene.empty()) return false;
        const auto path = fs::path(scene);
        if (path.filename() != "main.scene.json" || path.parent_path().filename() != "scenes") return false;
        const auto root = path.parent_path().parent_path();
        const auto file = root / module;
        std::error_code ec;
        if (!fs::is_regular_file(root / "genesis.project.json", ec) || !fs::is_regular_file(path, ec) ||
            fs::is_symlink(root / "scripts", ec) || fs::is_symlink(root / "scripts/lib", ec) ||
            !fs::is_regular_file(fs::symlink_status(file, ec)) || fs::file_size(file, ec) > 2048) return false;
        std::ifstream stream(file, std::ios::binary);
        std::string data{std::istreambuf_iterator<char>(stream), {}};
        Design d;
        if (data.compare(0, header.size(), header) != 0 || !parseModelPlan(data.substr(0, data.find('\n')), d) ||
            settings(d) != data) return false;
        project = {scene, d};
        return true;
    }

    bool revise(Project &project, const Design &d, std::string &error)
    {
        error.clear();
        Project current;
        if (!valid(d) || d.archetype != project.design.archetype || !read(project.scene, current) ||
            parameters(current.design) != parameters(project.design))
        {
            error = "Project changed or settings edited externally. Reopen the scene or create a new game.";
            return false;
        }
        const auto root = fs::path(project.scene).parent_path().parent_path();
        const auto scratch = root / "scripts/lib/.studio-update";
        std::error_code ec;
        if (!fs::create_directory(scratch, ec))
        {
            error = "Cannot start update. Check folder permissions or an unfinished .studio-update.";
            return false;
        }
        try
        {
            write(scratch / "settings.tmp", settings(d));
            fs::rename(scratch / "settings.tmp", root / module);
            project.design = d;
        }
        catch (const std::exception &e) { error = e.what(); }
        fs::remove_all(scratch, ec);
        return error.empty();
    }
}
