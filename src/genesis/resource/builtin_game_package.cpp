/*
 * Genesis Render - built-in game package descriptor loader
 */
#include "resource/builtin_game_package.hpp"

#include "external/json.hpp"

#include <cmath>
#include <limits>

namespace Genesis
{
    namespace GamePackage
    {
        namespace
        {
            bool fail(std::string &error, const std::string &message)
            {
                error = message;
                return false;
            }

            bool one(const nlohmann::json &object, const char *key, int expected, std::string &error)
            {
                if (!object.contains(key) || !object[key].is_number_integer() || object[key].get<int>() != expected)
                    return fail(error, std::string(key) + " must be " + std::to_string(expected));
                return true;
            }
        }

        const char *typeName(Type type)
        {
            switch (type)
            {
            case Type::FlappyBird: return "flappy_bird";
            case Type::Gomoku: return "gomoku";
            default: return "unknown";
            }
        }

        bool loadDescriptor(const AssetPackage &package, Descriptor &out, std::string &error)
        {
            error.clear();
            out = Descriptor{};
            if (!package.loaded()) return fail(error, "game package is not loaded");

            nlohmann::json manifest;
            try
            {
                manifest = nlohmann::json::parse(package.manifestJson());
            }
            catch (const std::exception &exception)
            {
                return fail(error, std::string("invalid package manifest JSON: ") + exception.what());
            }
            if (!manifest.contains("format") || !manifest["format"].is_string() ||
                manifest["format"].get<std::string>() != "genesis.builtin_game")
                return true; // Ordinary scene package: caller uses its scene entry.
            if (!one(manifest, "version_format", 1, error) || !one(manifest, "version", 1, error)) return false;
            if (!manifest.contains("game") || !manifest["game"].is_string())
                return fail(error, "built-in game package requires a game name");
            if (!manifest.contains("entry") || !manifest["entry"].is_string())
                return fail(error, "built-in game package requires an entry");

            Descriptor descriptor;
            const std::string game = manifest["game"].get<std::string>();
            if (game == "flappy_bird") descriptor.type = Type::FlappyBird;
            else if (game == "gomoku") descriptor.type = Type::Gomoku;
            else return fail(error, "unsupported built-in game: " + game);
            descriptor.name = package.name().empty() ? game : package.name();
            descriptor.entry = manifest["entry"].get<std::string>();
            if (descriptor.entry.empty() || descriptor.entry.front() == '/' || descriptor.entry.front() == '\\' ||
                descriptor.entry.find("..") != std::string::npos)
                return fail(error, "unsafe built-in game entry path");

            std::string text;
            if (!package.readText(descriptor.entry, text))
                return fail(error, "cannot read built-in game entry: " + descriptor.entry);
            nlohmann::json definition;
            try
            {
                definition = nlohmann::json::parse(text);
            }
            catch (const std::exception &exception)
            {
                return fail(error, std::string("invalid built-in game entry JSON: ") + exception.what());
            }
            if (!definition.contains("format") || !definition["format"].is_string() ||
                definition["format"].get<std::string>() != "genesis.builtin_game")
                return fail(error, "game entry format must be genesis.builtin_game");
            if (!one(definition, "version", 1, error)) return false;
            if (!definition.contains("game") || !definition["game"].is_string() ||
                definition["game"].get<std::string>() != game)
                return fail(error, "game names differ between package and entry");
            if (!definition.contains("config") || !definition["config"].is_object())
                return fail(error, "game entry requires a config object");

            static const char *allowed_flappy[] = {"gravity", "flap_velocity", "max_fall_speed", "pipe_speed",
                                                   "pipe_width", "pipe_spacing", "gap_height", "ground_height",
                                                   "fixed_step", "random_seed"};
            static const char *allowed_gomoku[] = {"ai_delay_seconds"};
            static const char *positive[] = {"gravity", "max_fall_speed", "pipe_speed", "pipe_width",
                                             "pipe_spacing", "gap_height", "ground_height", "fixed_step"};
            for (auto it = definition["config"].begin(); it != definition["config"].end(); ++it)
            {
                const std::string &key = it.key();
                bool allowed = false;
                if (descriptor.type == Type::FlappyBird)
                    for (const char *candidate : allowed_flappy) allowed = allowed || key == candidate;
                else
                    for (const char *candidate : allowed_gomoku) allowed = allowed || key == candidate;
                if (!allowed) return fail(error, "unknown game config key: " + key);
                if (!it.value().is_number()) return fail(error, "game config must contain finite numbers: " + key);
                const double value = it.value().get<double>();
                if (!std::isfinite(value)) return fail(error, "non-finite game config value: " + key);
                for (const char *candidate : positive)
                    if (key == candidate && value <= 0.0)
                        return fail(error, "game config must be positive: " + key);
                if (key == "flap_velocity" && value == 0.0) return fail(error, "flap_velocity must be non-zero");
                if (key == "ai_delay_seconds" && value < 0.0) return fail(error, "ai_delay_seconds must be non-negative");
                if (key == "random_seed" && (value < 0.0 || value > 4294967295.0 || std::floor(value) != value))
                    return fail(error, "random_seed must be a uint32 integer");
                descriptor.values.emplace(key, value);
            }
            out = std::move(descriptor);
            return true;
        }
    }
}
