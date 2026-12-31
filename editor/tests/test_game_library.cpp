#include "editor/core/game_library.hpp"
#include "editor/core/mobile_export.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <thread>

namespace fs = std::filesystem;
using Genesis::Editor::GameLibrary;
using Genesis::Editor::GameExport;
using Genesis::Editor::GameExportOptions;

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

static void write(const fs::path &path, const std::string &data)
{
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    CHECK(output << data);
}

#if defined(__APPLE__) || defined(__linux__)
// Stand in for Python, without touching any SDK, device or real project.
static int fakeCli(int argc, char **argv)
{
    if (argc == 7 && std::string(argv[3]) == "export-web" && std::string(argv[5]) == "-o")
    {
        write(fs::path(argv[6]) / "index.html", "Web");
        std::puts(R"({"ok":true,"product":"index.html","runtime_bundled":true,"serve_command":"sh serve.sh"})");
        return 0;
    }
    if (argc >= 17 && std::string(argv[7]) == "--format" && std::string(argv[8]) == "aab")
    {
        if (std::string(argv[15]) != "-o") return 5;
        const fs::path output(argv[16]);
        write(output / "test.aab", "signed");
        std::printf(R"({"ok":true,"product":"%s/test.aab","app_id":"test.game","version":"1.0","build_number":2,"format":"aab","signature_verified":%s})",
                    output.c_str(), output.filename() == "unverified" ? "false" : "true");
        return 0;
    }
    if (argc != 9 || fs::path(argv[2]).filename() != "genesis_cli.py" ||
        std::string(argv[3]) != "export-mobile" || !fs::is_directory(argv[4]) ||
        std::string(argv[5]) != "--platform" || std::string(argv[6]) != "android" ||
        std::string(argv[7]) != "-o") return 3;
    const fs::path output(argv[8]);
    if (output.filename() == "block")
    {
        write(output, "started");
        std::this_thread::sleep_for(std::chrono::seconds(30));
        return 4;
    }
    const std::string noise(1024 * 1024, 'x');
    std::fwrite(noise.data(), 1, noise.size(), stderr);
    if (output.filename() == "fail")
    {
        std::fprintf(stderr, "\nfixture diagnostic\n");
        return 9;
    }
    if (output.filename() == "invalid") std::puts("not JSON");
    else std::puts("{\n  \"ok\": true,\n  \"product\": \"A game.apk\", \"app_id\": \"test.game\"\n}");
    return 0;
}

static void testMobileJob(const fs::path &exe, const fs::path &root, const GameLibrary::Game &game)
{
    const char *python = std::getenv("GENESIS_STUDIO_PYTHON");
    const std::string original = python ? python : "";
    CHECK(setenv("GENESIS_STUDIO_PYTHON", exe.c_str(), 1) == 0);
    GameExport job;
    GameExportOptions opts;
    auto run = [&](const std::string &name) {
        opts.output = (root / name).string();
        CHECK(job.start(game, opts));
        CHECK(job.busy() && !job.start(game, opts));
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!job.poll() && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CHECK(!job.busy());
    };
    run("a path; $HOME");
    CHECK(job.result().ok && job.result().message.find("A game.apk") != std::string::npos);
    CHECK(job.result().message.find("test.game") != std::string::npos);
    run("fail");
    CHECK(!job.result().ok && job.result().message.find("fixture diagnostic") != std::string::npos);
    CHECK(job.result().message.size() < 9000);
    run("invalid");
    CHECK(!job.result().ok && job.result().message.find("JSON") != std::string::npos);
    opts.platform = "web";
    run("Web output #1");
    CHECK(job.result().ok && job.result().message.find("serve.sh") != std::string::npos);
    opts.platform = "aab";
    opts.signing_confirmed = true;
    opts.signing_config = "/tmp/config.local.json";
    opts.app_id = "test.game";
    opts.version = "1.0";
    opts.build_number = 2;
    run("signed");
    CHECK(job.result().ok && job.result().message.find("Signature verified") != std::string::npos);
    run("unverified");
    CHECK(!job.result().ok);
    opts = {};
    opts.output = (root / "block").string();
    CHECK(job.start(game, opts));
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!fs::exists(opts.output) && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(fs::exists(opts.output));
    job.shutdown();
    CHECK(!job.busy() && !job.result().ok && std::chrono::steady_clock::now() < until);
    CHECK(original.empty() ? !unsetenv("GENESIS_STUDIO_PYTHON") : !setenv("GENESIS_STUDIO_PYTHON", original.c_str(), 1));
}
#endif

static void testMobileOptions(const fs::path &home, const GameLibrary::Game &game, const GameLibrary::Game &package)
{
    GameExportOptions opts;
    CHECK(opts.target(game) == (home / "GenesisGames/First").string());
    CHECK(opts.target(package) == package.path);
    CHECK(opts.arguments(game).empty());
    opts.output = opts.defaultOutput(game, home);
    CHECK(!opts.output.empty() && opts.output != opts.defaultOutput(package, home));
    auto other = game;
    other.project_file = (home / "other/First/genesis.project.json").string();
    CHECK(opts.output != opts.defaultOutput(other, home));
    other.project_file.clear();
    CHECK(opts.arguments(other).empty()); // Loose scene, not a project.
    opts.device = "optional-serial";
    const auto defaults = opts.arguments(game);
    CHECK(defaults.size() == 9 && defaults[4] == opts.target(game) && defaults[8] == opts.output);
    opts.splat_lod = -1;
    CHECK(opts.arguments(game).empty());
    opts.splat_lod = 200000;
    opts.platform = "ios-simulator";
    CHECK(opts.output != opts.defaultOutput(game, home));
    opts.app_id = "com.example.demo";
    opts.app_name = "Display '\"; $(echo literal)";
    opts.icon = "/icons/app icon.png";
    opts.quality = "performance";
    opts.tier = "adaptive";
    CHECK(opts.arguments(package).empty());
    opts.tier = "auto";
    opts.trim_modules = true;
    opts.profile = true;
    opts.build_dir = "/tmp/my cache";
    opts.install_confirmed = true;
    const auto args = opts.arguments(package);
    const std::vector<std::string> expected = {"export-mobile", package.path, "--platform", opts.platform,
        "-o", opts.output, "--app-id", opts.app_id, "--app-name", opts.app_name, "--icon", opts.icon,
        "--quality", opts.quality, "--tier", opts.tier, "--modules", "auto", "--splat-lod", "200000",
        "--profile", "--install", "--device", opts.device, "--build-dir", opts.build_dir};
    CHECK(args.size() == expected.size() + 3 && std::equal(expected.begin(), expected.end(), args.begin() + 3));
    opts.platform = "ios";
    CHECK(opts.arguments(package).empty());
    opts.install_confirmed = false;
    opts.app_name = "--install";
    const auto device = opts.arguments(package);
    CHECK(!device.empty() && std::find(device.begin(), device.end(), "--install") == device.end());
    CHECK(std::find(device.begin(), device.end(), "--device") == device.end());
    opts.platform = "web";
    opts.output = opts.defaultOutput(package, home);
    const auto web = opts.arguments(package);
    CHECK(web.size() == 7 && web[3] == "export-web" && web[4] == package.path &&
          web[5] == "-o" && web[6] == opts.output && fs::path(web[6]).filename() == "web");
    opts.preview_web = true;
    const auto preview = opts.arguments(package);
    CHECK(preview.size() == 6 && preview[3] == "preview-web" && preview[4] == opts.output &&
          preview[5] == "--open-browser");
    opts.install_confirmed = true;
    CHECK(opts.arguments(package).empty());
    opts = {};
    opts.platform = "ipa";
    opts.output = opts.defaultOutput(package, home);
    opts.app_id = "com.example.game";
    opts.version = "1.2.3";
    opts.build_number = 42;
    opts.signing_config = "/path with spaces/config.local.json";
    opts.icon = "/tmp/icon.png";
    CHECK(opts.arguments(package).empty());
    opts.signing_confirmed = true;
    const auto ipa = opts.arguments(package);
    CHECK(ipa.size() >= 17 && ipa[6] == "ios" && ipa[7] == "--format" && ipa[8] == "ipa" &&
          ipa[10] == opts.signing_config && ipa[12] == opts.version && ipa[14] == "42");
    CHECK(std::find(ipa.begin(), ipa.end(), "--install") == ipa.end());
    opts.install_confirmed = true;
    CHECK(opts.arguments(package).empty());
}

static void test(const fs::path &root, const fs::path &exe)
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
    testMobileOptions(home, first, builtin);
#if defined(__APPLE__) || defined(__linux__)
    testMobileJob(exe, root, first);
#endif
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

int main(int argc, char **argv)
{
#if defined(__APPLE__) || defined(__linux__)
    if (argc > 1 && std::string(argv[1]) == "-B") return fakeCli(argc, argv);
#endif
    const auto root = fs::temp_directory_path() /
                      ("genesis_library_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(root)) return 2;
    int status = 0;
    try { test(fs::canonical(root), fs::canonical(argv[0])); }
    catch (const std::exception &e)
    {
        std::fprintf(stderr, "[GameLibrary] %s\n", e.what());
        status = 1;
    }
    fs::remove_all(root);
    return status;
}
