#include "editor/core/game_studio.hpp"
#include "game/project_manifest.hpp"
#include "external/json.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <stdexcept>

namespace fs = std::filesystem;
namespace Studio = Genesis::Editor::Studio;

#define CHECK(condition) do { if (!(condition)) throw std::runtime_error(#condition); ++checks; } while (false)

static std::string contents(const fs::path &path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

int main()
{
    const auto dir = fs::temp_directory_path() /
                     ("genesis_studio_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(dir)) return 2;
    int checks = 0, status = 0;
    try
    {
        auto p = Studio::propose("森林主题横版跳跃，速度：1.5，每个金币20分，降低难度", {}, false);
        CHECK(p.changed && p.design.archetype == "2d_platformer" && p.design.theme == "forest");
        CHECK(p.design.speed == 1.5f && p.design.difficulty == .75f && p.design.points == 20);
        CHECK(!Studio::propose("添加冲刺冷却", p.design, true).changed);
        auto next = Studio::propose("ocean card game, faster", p.design, true);
        CHECK(next.design.archetype == "2d_platformer" && next.design.speed == 1.75f);
        CHECK(next.design.points == 20 && next.design.theme == "ocean");
        CHECK(Studio::propose("3D 物理街机", {}, false).design.archetype == "3d_physics_arcade");
        CHECK(Studio::propose("做一个霓虹弹幕躲避游戏", p.design, false).design.archetype == "2d_top_down");
        CHECK(Studio::propose("卡牌对战", {}, false).design.archetype == "2d_ui_card");
        CHECK(Studio::propose("2D arcade", {}, false).design.archetype == "2d_arcade");
        CHECK(Studio::propose("记忆序列", {}, false).design.archetype == "2d_memory");
        CHECK(Studio::propose("海洋反应训练", {}, false).design.archetype == "2d_reflex");
        CHECK(Studio::propose("Echo Circuit", {}, true).design.archetype == "2d_top_down");
        Studio::Design d;
        CHECK(Studio::parseModelPlan(R"({"speed":2,"theme":"ocean","difficulty":1,"points":13,"archetype":"2d_ui_card"})", d));
        CHECK(d.points == 13 && d.speed == 2.f);
        CHECK(!Studio::parseModelPlan(R"({"speed":0,"theme":"neon","difficulty":1,"points":10,"archetype":"2d_ui_card"})", d));
        CHECK(!Studio::parseModelPlan(R"({"speed":1,"theme":"neon","difficulty":1,"points":10,"archetype":"bad"})", d));
        CHECK(!Studio::parseModelPlan(R"({"speed":1,"theme":"neon","difficulty":1,"points":10,"archetype":"2d_arcade","script":"x"})", d));
        CHECK(!Studio::parseModelPlan("not JSON", d));
        std::string error;
        Studio::Project project;
        std::set<std::string> storage_ids;
        for (const auto &entry : Studio::templates)
        {
            const auto root = dir / (std::string("测试 ") + entry.id);
            d.archetype = entry.id;
            CHECK(Studio::create(root.string(), "My Game", d, project, error));
            CHECK(!Studio::create(root.string(), "Other", d, project, error));
            Genesis::Game::ProjectManifest manifest;
            CHECK(Genesis::Game::ProjectManifest::loadFromPath(root.string(), manifest));
            std::vector<std::string> errors;
            CHECK(Genesis::Game::ProjectManifest::validate(manifest, errors));
            CHECK(manifest.archetype == d.archetype && manifest.resolvedEntryScene() == project.scene);
            const auto scene = contents(project.scene);
            CHECK(nlohmann::json::parse(scene).at("entities").back()["components"]["script"]["path"] == "scripts/main.lua");
            auto main = root / "scripts/main.lua";
            CHECK(!manifest.storage_namespace.empty() && storage_ids.insert(manifest.storage_namespace).second);
            CHECK(contents(main).find("storage:setNamespace('" + manifest.storage_namespace + "')") == 0);
            CHECK(contents(main).find("lib.studio") != std::string::npos);
            const auto lib = root / "scripts/lib";
            CHECK(size_t(std::distance(fs::directory_iterator(lib), fs::directory_iterator())) == entry.modules.size());
            for (const auto &name : entry.modules)
            {
                CHECK(fs::file_size(lib / (name + ".lua")) > 0);
                CHECK(!Studio::moduleDescription(name).empty());
            }
            std::ofstream(main, std::ios::app) << "\n-- user edits\n";
            const auto script = contents(main);
            Studio::Project stale;
            CHECK(Studio::read(project.scene, stale));
            CHECK(stale.design.archetype == d.archetype && stale.design.points == 13);
            auto tuned = d;
            tuned.points = 32;
            CHECK(Studio::revise(project, tuned, error));
            CHECK(!Studio::revise(stale, d, error));
            CHECK(Studio::read(project.scene, stale) && stale.design.points == 32);
            CHECK(contents(main) == script && contents(project.scene) == scene);
            std::ofstream(root / "scripts/lib/studio.lua", std::ios::app) << "-- edited\n";
            CHECK(!Studio::revise(project, d, error));
        }
        d.theme = "not a theme";
        CHECK(!Studio::create((dir / "invalid").string(), "Project", d, project, error));
        CHECK(!fs::exists(dir / "invalid"));
        std::printf("[Studio] %d checks passed.\n", checks);
    }
    catch (const std::exception &e)
    {
        std::fprintf(stderr, "[Studio] Failed after %d checks: %s\n", checks, e.what());
        status = 1;
    }
    fs::remove_all(dir);
    return status;
}
