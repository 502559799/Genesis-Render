/*
 * Genesis Render - declarative built-in game packages (.gpkg)
 */
#ifndef __GENESIS_BUILTIN_GAME_PACKAGE_HPP__
#define __GENESIS_BUILTIN_GAME_PACKAGE_HPP__

#include "resource/asset_package.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>

namespace Genesis
{
    namespace GamePackage
    {
        enum class Type : uint32_t
        {
            Unknown = 0,
            FlappyBird,
            Gomoku,
        };

        struct Descriptor
        {
            Type type = Type::Unknown;
            std::string name;
            std::string entry;
            std::unordered_map<std::string, double> values;
        };

        const char *typeName(Type type);

        // A standard scene package returns false with type == Unknown and an
        // empty error. A package declaring genesis.builtin_game is validated
        // strictly; malformed descriptors/configurations produce an error.
        bool loadDescriptor(const AssetPackage &package, Descriptor &out, std::string &error);
    }
}

#endif // __GENESIS_BUILTIN_GAME_PACKAGE_HPP__
