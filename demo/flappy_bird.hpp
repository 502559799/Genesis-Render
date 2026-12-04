/*
 * Genesis Render - backend-independent Flappy Bird demo game
 */
#ifndef __GENESIS_DEMO_FLAPPY_BIRD_HPP__
#define __GENESIS_DEMO_FLAPPY_BIRD_HPP__

#include "foundation_layer/math/math.hpp"
#include "renderer/command_buffer.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace Demo
{
    class FlappyBirdGame
    {
    public:
        static constexpr float kWorldWidth = 960.0f;
        static constexpr float kWorldHeight = 540.0f;

        enum class State : uint32_t
        {
            Ready = 0,
            Playing,
            GameOver,
        };

        struct Config
        {
            float gravity = 1450.0f;
            float flap_velocity = -450.0f;
            float max_fall_speed = 720.0f;
            float pipe_speed = 210.0f;
            float pipe_width = 66.0f;
            float pipe_spacing = 320.0f;
            float gap_height = 168.0f;
            float ground_height = 72.0f;
            float fixed_step = 1.0f / 120.0f;
            uint32_t random_seed = 0xF1A9B17Du;
        };

        struct Pipe
        {
            float x = 0.0f;
            float gap_center = 0.0f;
            bool scored = false;
        };

        FlappyBirdGame();
        explicit FlappyBirdGame(const Config &config);

        void setConfig(const Config &config);
        void restart();
        void flap();
        void togglePause();
        void update(float delta_seconds);
        void render(Genesis::Render::CommandBuffer &commands, uint32_t width, uint32_t height,
                    const std::string &backend = std::string{}) const;

        State state() const { return state_; }
        const char *stateName() const;
        bool paused() const { return paused_; }
        float birdY() const { return bird_y_; }
        float birdVelocity() const { return bird_velocity_; }
        float birdX() const { return 247.5f; }
        float groundY() const { return kWorldHeight - config_.ground_height; }
        uint32_t score() const { return score_; }
        uint32_t bestScore() const { return best_score_; }
        uint32_t flapCount() const { return flap_count_; }
        float elapsedSeconds() const { return elapsed_; }
        const Config &config() const { return config_; }
        const std::vector<Pipe> &pipes() const { return pipes_; }

    private:
        float random01();
        float chooseGapCenter();
        void spawnPipe(float x);
        void step(float dt);
        bool collides(const Pipe &pipe) const;
        void gameOver();

        Config config_;
        State state_ = State::Ready;
        std::vector<Pipe> pipes_;
        float bird_y_ = 247.5f;
        float bird_velocity_ = 0.0f;
        float accumulator_ = 0.0f;
        float elapsed_ = 0.0f;
        float play_time_ = 0.0f;
        uint32_t random_state_ = 1;
        uint32_t score_ = 0;
        uint32_t best_score_ = 0;
        uint32_t flap_count_ = 0;
        bool paused_ = false;
    };
}

#endif // __GENESIS_DEMO_FLAPPY_BIRD_HPP__
