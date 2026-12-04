/*
 * Genesis Render - built-in game package configuration mapping
 */
#include "builtin_game_runtime.hpp"

namespace Demo
{
    bool configureFlappyFromPackage(FlappyBirdGame &game, const Genesis::GamePackage::Descriptor &descriptor,
                                    std::string &error)
    {
        if (descriptor.type != Genesis::GamePackage::Type::FlappyBird)
        {
            error = "package is not a Flappy Bird game";
            return false;
        }
        FlappyBirdGame::Config config = game.config();
        for (const auto &value : descriptor.values)
        {
            if (value.first == "gravity") config.gravity = (float)value.second;
            else if (value.first == "flap_velocity") config.flap_velocity = (float)value.second;
            else if (value.first == "max_fall_speed") config.max_fall_speed = (float)value.second;
            else if (value.first == "pipe_speed") config.pipe_speed = (float)value.second;
            else if (value.first == "pipe_width") config.pipe_width = (float)value.second;
            else if (value.first == "pipe_spacing") config.pipe_spacing = (float)value.second;
            else if (value.first == "gap_height") config.gap_height = (float)value.second;
            else if (value.first == "ground_height") config.ground_height = (float)value.second;
            else if (value.first == "fixed_step") config.fixed_step = (float)value.second;
            else if (value.first == "random_seed") config.random_seed = (uint32_t)value.second;
        }
        game.setConfig(config);
        error.clear();
        return true;
    }

    bool configureGomokuFromPackage(GomokuGame &game, const Genesis::GamePackage::Descriptor &descriptor,
                                    std::string &error)
    {
        if (descriptor.type != Genesis::GamePackage::Type::Gomoku)
        {
            error = "package is not a Gomoku game";
            return false;
        }
        GomokuGame::Config config = game.config();
        for (const auto &value : descriptor.values)
            if (value.first == "ai_delay_seconds") config.ai_delay_seconds = (float)value.second;
        game.setConfig(config);
        error.clear();
        return true;
    }
}
