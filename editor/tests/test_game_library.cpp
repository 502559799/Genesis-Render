#include "editor/core/game_library.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace fs = std::filesystem;
using Genesis::Editor::GameLibrary;

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

static void write(const fs::path &path, const std::string &data)
{
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    CHECK(output << data);
}

static void test(const fs::path &root)
{
    const auto home = root / "home", packages = root / "packages";
    const auto games = home / "GenesisGames", project = games / "First";
    const auto custom = home / "Other", loose = root / "Outside/scenes/main.scene.json";
    const auto scene = project / "assets/scenes/main.scene.json";
    const auto thumbnail = project / ".studio/preview.png";
    const auto settings = home / ".config/genesis-render/game-center.json";
    const auto archive = root / "Export.gpkg";
    const auto bundled = fs::path(GENESIS_ASSET_DIR) / "packages";
    fs::create_directories(packages);
    fs::copy_file(bundled / "cascade.gpkg", archive);
    fs::copy_file(bundled / "gomoku.gpkg", packages / "gomoku.gpkg");
    write(project / "genesis.project.json",
          R"({"name":"First","asset_root":"assets","entry_scene":"scenes/main.scene.json","archetype":"2d_arcade"})");
    write(scene, "{}");
    write(loose, "{}");
    write(thumbnail, std::string(32, 'x'));
    write(project / "cover.png", std::string(32, 'y'));
    write(games / ".cache/bad.gpkg", "hidden");
    write(custom / "Broken/genesis.project.json", R"({"name":"Broken","entry_scene":"../main.scene.json"})");
    write(custom / "Missing/genesis.project.json", R"({"name":"Missing","entry_scene":"main.scene.json"})");
    fs::create_directory_symlink(custom, games / "link");
    fs::create_symlink(archive, games / "alias.gpkg");

    GameLibrary library(home, packages);
    CHECK(library.syncSettings() && !fs::exists(settings));
    CHECK(!library.setFolder((games / ".cache").string()));
    CHECK(!library.setFolder((games / "link").string()));
    CHECK(library.setFolder(games.string()));
    library.refresh(scene.string());
    CHECK(library.games().size() == 2);
    const auto first = library.games()[library.games().front().package ? 1 : 0];
    CHECK(first.title == "First" && first.archetype == "2d_arcade" && GameLibrary::available(first));
    CHECK(first.path == scene.string() && first.cover.path == thumbnail.string());
    CHECK(GameLibrary::readCover(first.cover).size() == 32);
    const auto &builtin = library.games()[library.games().front().package ? 0 : 1];
    CHECK(builtin.package && builtin.player_only && GameLibrary::available(builtin));
    const auto examples = root / "examples";
    write(examples / "Sample/genesis.project.json", R"({"name":"Sample","entry_scene":"scenes/main.scene.json"})");
    write(examples / "Sample/scenes/main.scene.json", "{}");
    GameLibrary with_examples(home, packages, examples);
    with_examples.refresh("");
    CHECK(with_examples.games().size() == 3);
    CHECK(std::count_if(with_examples.games().begin(), with_examples.games().end(), [](const auto &g) {
        return g.title == "Sample" && !g.package && GameLibrary::available(g);
    }) == 1);
    const auto verified = project / "packages/studio-verified.gpkg";
    fs::create_directories(verified.parent_path());
    fs::copy_file(archive, verified);
    library.refresh("");
    CHECK(library.games().size() == 3);
    CHECK(std::count_if(library.games().begin(), library.games().end(), [](const auto &g) {
        return g.package && g.verified_copy && GameLibrary::available(g);
    }) == 1);
    fs::remove(verified);

    CHECK(library.setFolder("~/Other"));
    library.remember(archive.string());
    library.remember(loose.string());
    library.remember((root / "./Export.gpkg").string());
    CHECK(library.syncSettings());
    GameLibrary reopened(home, packages);
    reopened.remember(scene.string()); // opened before first library draw
    CHECK(reopened.syncSettings() && reopened.folder() == custom.string());
    reopened.refresh(scene.string());
    CHECK(reopened.games().size() == 6);
    CHECK(reopened.games()[0].path == scene.string() && reopened.games()[1].path == archive.string());
    CHECK(reopened.games()[2].path == loose.string());
    CHECK(std::count_if(reopened.games().begin(), reopened.games().end(), GameLibrary::available) == 4);

    fs::remove(archive);
    fs::remove(scene);
    fs::create_symlink(loose, scene);
    fs::remove(thumbnail);
    fs::create_symlink(project / "cover.png", thumbnail);
    CHECK(!GameLibrary::available(first) && !GameLibrary::available(reopened.games()[1]));
    CHECK(GameLibrary::readCover(first.cover).empty());
    reopened.refresh("");
    for (const auto &game : reopened.games())
    {
        if (game.path == archive.string()) CHECK(game.problem == "Missing package");
        if (game.path == first.path) CHECK(!game.problem.empty() && game.cover.path == (project / "cover.png").string());
    }
    fs::remove(settings);
    fs::create_symlink(loose, settings);
    reopened.remember(loose.string());
    CHECK(!reopened.syncSettings() && fs::is_symlink(settings) && fs::file_size(loose) == 2);
}

int main()
{
    const auto root = fs::temp_directory_path() /
                      ("genesis_library_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(root)) return 2;
    int status = 0;
    try { test(fs::canonical(root)); }
    catch (const std::exception &e)
    {
        std::fprintf(stderr, "[GameLibrary] %s\n", e.what());
        status = 1;
    }
    fs::remove_all(root);
    return status;
}
