/*
 * Genesis Render - apply validated package descriptors to built-in game runtimes
 */
#ifndef __GENESIS_DEMO_BUILTIN_GAME_RUNTIME_HPP__
#define __GENESIS_DEMO_BUILTIN_GAME_RUNTIME_HPP__

#include "flappy_bird.hpp"
#include "gomoku.hpp"
#include "resource/builtin_game_package.hpp"

namespace Demo
{
    bool configureFlappyFromPackage(FlappyBirdGame &game, const Genesis::GamePackage::Descriptor &descriptor,
                                    std::string &error);
    bool configureGomokuFromPackage(GomokuGame &game, const Genesis::GamePackage::Descriptor &descriptor,
                                    std::string &error);
}

#endif // __GENESIS_DEMO_BUILTIN_GAME_RUNTIME_HPP__
