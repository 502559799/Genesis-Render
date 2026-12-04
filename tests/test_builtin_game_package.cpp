/*
 * Genesis Render - built-in game package loading and validation tests
 */
#include "test_framework.hpp"
#include "test_gpu_utils.hpp"

#include "builtin_game_runtime.hpp"
#include "resource/builtin_game_package.hpp"

#include <chrono>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

using namespace Genesis;
using Demo::FlappyBirdGame;
using Demo::GomokuGame;

namespace
{
    uint32_t u32(const std::vector<uint8_t> &data, size_t offset)
    {
        return (uint32_t)data[offset] | ((uint32_t)data[offset + 1] << 8) |
               ((uint32_t)data[offset + 2] << 16) | ((uint32_t)data[offset + 3] << 24);
    }

    std::string packagePath(const char *name)
    {
        return ResourceIO::joinPath(gpu_test::assetPath("packages"), name);
    }

    bool corruptEntry(const std::string &source, const std::string &entry, const std::string &destination)
    {
        std::vector<uint8_t> data;
        if (!ResourceIO::readFile(source, data) || data.size() < 24) return false;
        AssetPackage package;
        if (!package.loadFromFile(source)) return false;
        const PackageEntry *target = package.find(entry);
        if (!target) return false;
        const uint32_t count = u32(data, 12);
        const uint32_t manifest_size = u32(data, 16);
        size_t cursor = 20 + manifest_size;
        for (uint32_t i = 0; i < count; ++i)
        {
            if (cursor + 4 > data.size()) return false;
            const uint32_t path_size = u32(data, cursor);
            cursor += 4 + path_size + 20;
        }
        const size_t data_start = cursor + 4;
        const size_t corrupt_offset = data_start + target->offset;
        if (corrupt_offset >= data.size()) return false;
        data[corrupt_offset] ^= 0x5a;
        std::ofstream out(destination, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char *>(data.data()), (std::streamsize)data.size());
        return out.good();
    }
}

TEST(game_package, flappy_descriptor_configures_actual_runtime)
{
    AssetPackage package;
    std::string error;
    CHECK(package.loadFromFile(packagePath("flappy_bird.gpkg"), &error));
    GamePackage::Descriptor descriptor;
    CHECK(GamePackage::loadDescriptor(package, descriptor, error));
    CHECK(error.empty());
    CHECK(descriptor.type == GamePackage::Type::FlappyBird);
    CHECK(descriptor.entry == "config/game.json");
    FlappyBirdGame game;
    CHECK(Demo::configureFlappyFromPackage(game, descriptor, error));
    CHECK_NEAR(game.config().gravity, 1500.0, 1e-5);
    CHECK_NEAR(game.config().flap_velocity, -460.0, 1e-5);
    CHECK_NEAR(game.config().pipe_speed, 234.0, 1e-5);
    CHECK_NEAR(game.config().pipe_width, 96.0, 1e-5);
    CHECK_NEAR(game.config().pipe_spacing, 336.0, 1e-5);
    CHECK_NEAR(game.config().gap_height, 176.0, 1e-5);
    CHECK(game.config().random_seed == 123456789);
    CHECK_NEAR(game.config().fixed_step, 1.0 / 120.0, 1e-8);
    CHECK(game.state() == FlappyBirdGame::State::Ready);
    GomokuGame wrong_type;
    CHECK(!Demo::configureGomokuFromPackage(wrong_type, descriptor, error));
}

TEST(game_package, gomoku_descriptor_drives_ai_delay)
{
    AssetPackage package;
    std::string error;
    CHECK(package.loadFromFile(packagePath("gomoku.gpkg"), &error));
    GamePackage::Descriptor descriptor;
    CHECK(GamePackage::loadDescriptor(package, descriptor, error));
    CHECK(descriptor.type == GamePackage::Type::Gomoku);
    GomokuGame game;
    CHECK(Demo::configureGomokuFromPackage(game, descriptor, error));
    CHECK_NEAR(game.config().ai_delay_seconds, 0.05, 1e-6);
    CHECK(game.placeHuman(7, 7));
    game.update(0.049f);
    CHECK(game.moveCount() == 1);
    game.update(0.002f);
    CHECK(game.moveCount() == 2);
    CHECK(game.state() == GomokuGame::State::HumanTurn);
    FlappyBirdGame wrong_type;
    CHECK(!Demo::configureFlappyFromPackage(wrong_type, descriptor, error));
}

TEST(game_package, scene_package_compatibility_and_corruption_rejection)
{
    AssetPackage scene_package;
    std::string error;
    CHECK(scene_package.loadFromFile(packagePath("cascade.gpkg"), &error));
    GamePackage::Descriptor descriptor;
    CHECK(GamePackage::loadDescriptor(scene_package, descriptor, error));
    CHECK(descriptor.type == GamePackage::Type::Unknown);
    CHECK(error.empty());

    const std::string corrupted = "/tmp/genesis_corrupt_game_" +
                                  std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count()) + ".gpkg";
    CHECK(corruptEntry(packagePath("flappy_bird.gpkg"), "config/game.json", corrupted));
    AssetPackage package;
    CHECK(package.loadFromFile(corrupted, &error));
    CHECK(!GamePackage::loadDescriptor(package, descriptor, error));
    CHECK(!error.empty());
    CHECK(std::remove(corrupted.c_str()) == 0);
}
