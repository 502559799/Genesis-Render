/*
 * Genesis Render - deterministic Flappy Bird simulation and RHI command drawing
 */
#include "flappy_bird.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace Demo
{
    namespace
    {
        float positive(float value, float fallback)
        {
            return std::isfinite(value) && value > 0.0f ? value : fallback;
        }
    }

    FlappyBirdGame::FlappyBirdGame() : FlappyBirdGame(Config{}) {}

    FlappyBirdGame::FlappyBirdGame(const Config &config) : config_(config)
    {
        setConfig(config_);
    }

    void FlappyBirdGame::setConfig(const Config &config)
    {
        config_ = config;
        config_.gravity = positive(config.gravity, 1450.0f);
        config_.flap_velocity = std::isfinite(config.flap_velocity) && config.flap_velocity != 0.0f
                                    ? -std::fabs(config.flap_velocity) : -450.0f;
        config_.max_fall_speed = positive(config.max_fall_speed, 720.0f);
        config_.pipe_speed = positive(config.pipe_speed, 210.0f);
        config_.pipe_width = positive(config.pipe_width, 92.0f);
        config_.pipe_spacing = std::max(config.pipe_width + 80.0f, positive(config.pipe_spacing, 320.0f));
        config_.gap_height = std::max(32.0f, positive(config.gap_height, 168.0f));
        config_.ground_height = std::clamp(positive(config.ground_height, 64.0f), 24.0f, kWorldHeight * 0.4f);
        config_.fixed_step = std::clamp(positive(config.fixed_step, 1.0f / 120.0f), 1.0f / 1000.0f, 1.0f / 20.0f);
        restart();
    }

    void FlappyBirdGame::restart()
    {
        state_ = State::Ready;
        bird_y_ = 240.0f;
        bird_velocity_ = 0.0f;
        accumulator_ = 0.0f;
        elapsed_ = 0.0f;
        play_time_ = 0.0f;
        score_ = 0;
        flap_count_ = 0;
        paused_ = false;
        random_state_ = config_.random_seed ? config_.random_seed : 0xF1A9B17Du;
        pipes_.clear();
        for (uint32_t i = 0; i < 4; ++i)
            spawnPipe(kWorldWidth * 0.78f + (float)i * config_.pipe_spacing);
    }

    void FlappyBirdGame::flap()
    {
        if (state_ == State::GameOver) restart();
        if (state_ == State::Ready) state_ = State::Playing;
        if (state_ != State::Playing || paused_) return;
        bird_velocity_ = config_.flap_velocity;
        ++flap_count_;
    }

    void FlappyBirdGame::togglePause()
    {
        if (state_ == State::Playing) paused_ = !paused_;
    }

    float FlappyBirdGame::random01()
    {
        // xorshift32: deterministic on every host and backend.
        random_state_ ^= random_state_ << 13;
        random_state_ ^= random_state_ >> 17;
        random_state_ ^= random_state_ << 5;
        return (float)(random_state_ & 0x00ffffffu) / 16777216.0f;
    }

    float FlappyBirdGame::chooseGapCenter()
    {
        const float half = config_.gap_height * 0.5f;
        const float minimum = half + 28.0f;
        const float maximum = groundY() - half - 28.0f;
        if (minimum > maximum) return groundY() * 0.5f;
        return minimum + random01() * (maximum - minimum);
    }

    void FlappyBirdGame::spawnPipe(float x)
    {
        pipes_.push_back(Pipe{x, chooseGapCenter(), false});
    }

    bool FlappyBirdGame::collides(const Pipe &pipe) const
    {
        const float bird_left = birdX() - 20.0f;
        const float bird_right = birdX() + 25.0f;
        if (bird_right < pipe.x || bird_left > pipe.x + config_.pipe_width) return false;
        const float gap_top = pipe.gap_center - config_.gap_height * 0.5f;
        const float gap_bottom = pipe.gap_center + config_.gap_height * 0.5f;
        return bird_y_ - 15.0f < gap_top || bird_y_ + 15.0f > gap_bottom;
    }

    void FlappyBirdGame::gameOver()
    {
        if (state_ == State::GameOver) return;
        state_ = State::GameOver;
        bird_velocity_ = 0.0f;
        best_score_ = std::max(best_score_, score_);
        paused_ = false;
    }

    void FlappyBirdGame::step(float dt)
    {
        if (state_ == State::Ready)
        {
            bird_y_ = 240.0f + std::sin(elapsed_ * 3.0f) * 8.0f;
            return;
        }
        if (state_ != State::Playing) return;

        play_time_ += dt;
        bird_velocity_ = std::min(config_.max_fall_speed, bird_velocity_ + config_.gravity * dt);
        bird_y_ += bird_velocity_ * dt;
        for (Pipe &pipe : pipes_) pipe.x -= config_.pipe_speed * dt;

        for (auto it = pipes_.begin(); it != pipes_.end();)
        {
            if (it->x + config_.pipe_width >= 0.0f)
            {
                ++it;
                continue;
            }
            it = pipes_.erase(it);
        }
        float rightmost = kWorldWidth;
        for (const Pipe &pipe : pipes_) rightmost = std::max(rightmost, pipe.x);
        while (pipes_.size() < 4)
        {
            rightmost += config_.pipe_spacing;
            spawnPipe(rightmost);
        }

        for (const Pipe &pipe : pipes_)
            if (collides(pipe))
            {
                gameOver();
                return;
            }
        if (bird_y_ + 15.0f >= groundY() || bird_y_ - 15.0f <= 0.0f)
        {
            bird_y_ = std::clamp(bird_y_, 15.0f, groundY() - 15.0f);
            gameOver();
            return;
        }
        for (Pipe &pipe : pipes_)
        {
            if (!pipe.scored && pipe.x + config_.pipe_width < birdX())
            {
                pipe.scored = true;
                ++score_;
                best_score_ = std::max(best_score_, score_);
            }
        }
    }

    void FlappyBirdGame::update(float delta_seconds)
    {
        if (!std::isfinite(delta_seconds) || delta_seconds <= 0.0f || paused_) return;
        delta_seconds = std::min(delta_seconds, 0.25f);
        elapsed_ += delta_seconds;
        accumulator_ += delta_seconds;
        while (accumulator_ + 1e-7f >= config_.fixed_step)
        {
            step(config_.fixed_step);
            accumulator_ -= config_.fixed_step;
            if (accumulator_ < 0.0f) accumulator_ = 0.0f;
        }
    }

    const char *FlappyBirdGame::stateName() const
    {
        switch (state_)
        {
        case State::Ready: return "READY";
        case State::Playing: return paused_ ? "PAUSED" : "PLAYING";
        case State::GameOver: return "GAME OVER";
        }
        return "UNKNOWN";
    }

    void FlappyBirdGame::render(Genesis::Render::CommandBuffer &commands, uint32_t width, uint32_t height,
                                const std::string &backend) const
    {
        using Genesis::Math::Color;
        using Genesis::Text::TextAlign;
        if (!width || !height) return;
        const float scale = std::min((float)width / kWorldWidth, (float)height / kWorldHeight);
        const float offset_x = ((float)width - kWorldWidth * scale) * 0.5f;
        const float offset_y = ((float)height - kWorldHeight * scale) * 0.5f;

        auto rect = [&](float x, float y, float w, float h, const Color &color)
        {
            if (w > 0 && h > 0) commands.drawRect(offset_x + x * scale, offset_y + y * scale, w * scale, h * scale, color);
        };
        auto outline = [&](float x, float y, float w, float h, const Color &color, float thickness = 2.0f)
        {
            commands.drawRectOutline(offset_x + x * scale, offset_y + y * scale, w * scale, h * scale,
                                     color, std::max(1.0f, thickness * scale));
        };
        auto text = [&](const std::string &value, float x, float y, float size, const Color &color,
                        TextAlign align = TextAlign::Left, float outline_size = 0.08f)
        {
            commands.drawText(value, offset_x + x * scale, offset_y + y * scale, size * scale, color, align,
                              outline_size, Color(0.025f, 0.035f, 0.05f, 1.0f));
        };
        auto line = [&](float x0, float y0, float x1, float y1, const Color &color, float thickness)
        {
            commands.drawLine2D(Genesis::Math::Vec2(offset_x + x0 * scale, offset_y + y0 * scale),
                                Genesis::Math::Vec2(offset_x + x1 * scale, offset_y + y1 * scale),
                                color, std::max(1.0f, thickness * scale));
        };

        commands.drawRect(0, 0, (float)width, (float)height, Color(0.018f, 0.025f, 0.045f, 1.0f));
        rect(0, 0, kWorldWidth, kWorldHeight, Color(0.28f, 0.62f, 0.82f, 1.0f));
        rect(0, 180, kWorldWidth, 160, Color(0.36f, 0.69f, 0.86f, 1.0f));
        rect(0, 340, kWorldWidth, groundY() - 340.0f, Color(0.56f, 0.78f, 0.88f, 1.0f));

        // Slow cloud parallax and a blocky distant skyline.
        const float cloud_span = kWorldWidth + 240.0f;
        const float cloud_y[4] = {62, 124, 84, 154};
        for (uint32_t i = 0; i < 4; ++i)
        {
            float x = std::fmod(140.0f + (float)i * 280.0f - play_time_ * 12.0f, cloud_span);
            if (x < 0.0f) x += cloud_span;
            x -= 120.0f;
            const float y = cloud_y[i];
            rect(x, y + 12, 112, 24, Color(0.92f, 0.96f, 0.98f, 0.82f));
            rect(x + 20, y, 42, 36, Color(0.92f, 0.96f, 0.98f, 0.82f));
            rect(x + 58, y + 5, 34, 31, Color(0.92f, 0.96f, 0.98f, 0.82f));
        }
        const float skyline_span = kWorldWidth + 120.0f;
        for (uint32_t i = 0; i < 18; ++i)
        {
            float x = std::fmod((float)i * 66.0f - play_time_ * 34.0f, skyline_span);
            if (x < 0.0f) x += skyline_span;
            x -= 60.0f;
            const float building_height = 36.0f + (float)((i * 37) % 72);
            rect(x, groundY() - building_height, 54, building_height, Color(0.28f, 0.48f, 0.58f, 1.0f));
            for (uint32_t wy = 0; wy < 3; ++wy)
                rect(x + 10, groundY() - building_height + 12 + (float)wy * 16, 8, 5,
                     Color(0.80f, 0.83f, 0.65f, 0.65f));
        }

        // Pipes are drawn from the exact same rectangles used by collision.
        for (const Pipe &pipe : pipes_)
        {
            const float gap_top = pipe.gap_center - config_.gap_height * 0.5f;
            const float gap_bottom = pipe.gap_center + config_.gap_height * 0.5f;
            const Color body(0.16f, 0.58f, 0.22f, 1.0f);
            const Color highlight(0.36f, 0.78f, 0.32f, 1.0f);
            const Color dark(0.045f, 0.22f, 0.08f, 1.0f);
            if (gap_top > 0.0f)
            {
                rect(pipe.x, 0, config_.pipe_width, gap_top, body);
                rect(pipe.x + 10, 0, 13, gap_top, highlight);
                outline(pipe.x, -2, config_.pipe_width, gap_top + 2, dark);
                if (gap_top > 20.0f)
                {
                    rect(pipe.x - 7, gap_top - 26, config_.pipe_width + 14, 26, body);
                    rect(pipe.x - 7, gap_top - 26, 12, 26, highlight);
                    outline(pipe.x - 7, gap_top - 26, config_.pipe_width + 14, 26, dark);
                }
            }
            if (gap_bottom < groundY())
            {
                rect(pipe.x, gap_bottom, config_.pipe_width, groundY() - gap_bottom, body);
                rect(pipe.x + 10, gap_bottom, 13, groundY() - gap_bottom, highlight);
                outline(pipe.x, gap_bottom, config_.pipe_width, groundY() - gap_bottom, dark);
                rect(pipe.x - 7, gap_bottom, config_.pipe_width + 14, 26, body);
                rect(pipe.x - 7, gap_bottom, 12, 26, highlight);
                outline(pipe.x - 7, gap_bottom, config_.pipe_width + 14, 26, dark);
            }
        }

        // Ground and deterministic moving stripes.
        rect(0, groundY(), kWorldWidth, config_.ground_height, Color(0.48f, 0.35f, 0.18f, 1.0f));
        rect(0, groundY(), kWorldWidth, 13, Color(0.38f, 0.72f, 0.24f, 1.0f));
        rect(0, groundY() + 13, kWorldWidth, 6, Color(0.20f, 0.42f, 0.13f, 1.0f));
        for (uint32_t i = 0; i < 24; ++i)
        {
            float x = std::fmod((float)i * 52.0f - play_time_ * config_.pipe_speed, kWorldWidth + 60.0f);
            if (x < 0.0f) x += kWorldWidth + 60.0f;
            line(x - 24, kWorldHeight, x + 12, groundY() + 20, Color(0.62f, 0.46f, 0.24f, 1.0f), 5.0f);
        }

        // Pixel-art bird; wing animation is simulation-time based.
        const float bx = birdX();
        const float by = bird_y_;
        const float wing = std::sin(elapsed_ * 18.0f) * 7.0f;
        rect(bx - 24, by - 14, 49, 31, Color(0.96f, 0.72f, 0.12f, 1.0f));
        outline(bx - 24, by - 14, 49, 31, Color(0.18f, 0.14f, 0.05f, 1.0f), 2.0f);
        rect(bx + 4, by - 22, 27, 24, Color(1.0f, 0.80f, 0.20f, 1.0f));
        rect(bx + 13, by - 18, 10, 10, Color(1.0f, 1.0f, 0.95f, 1.0f));
        rect(bx + 19, by - 16, 5, 6, Color(0.03f, 0.04f, 0.05f, 1.0f));
        rect(bx + 29, by - 7, 20, 10, Color(0.98f, 0.35f, 0.08f, 1.0f));
        rect(bx - 32, by - 6, 12, 14, Color(0.88f, 0.52f, 0.08f, 1.0f));
        rect(bx - 12, by + wing - 2, 28, 15, Color(0.92f, 0.48f, 0.08f, 1.0f));
        outline(bx - 12, by + wing - 2, 28, 15, Color(0.28f, 0.18f, 0.04f, 1.0f), 1.5f);

        text(std::to_string(score_), kWorldWidth * 0.5f, 18, 46, Color(1, 1, 1, 1), TextAlign::Center, 0.15f);
        text("BEST " + std::to_string(best_score_), 890, 24, 17, Color(0.96f, 0.90f, 0.55f, 1.0f), TextAlign::Right);
        text(stateName(), 24, 25, 17, Color(0.93f, 0.98f, 1.0f, 1.0f));
        if (!backend.empty())
            text(backend + "  |  shared CommandBuffer / RHI", 18, kWorldHeight - 19, 13,
                 Color(0.90f, 0.94f, 1.0f, 1.0f));
        text("SPACE / CLICK: FLAP    P: PAUSE    R: RESTART", 940, kWorldHeight - 19, 13,
             Color(0.90f, 0.94f, 1.0f, 1.0f), TextAlign::Right);

        if (state_ == State::Ready)
        {
            rect(285, 150, 390, 152, Color(0.035f, 0.07f, 0.11f, 0.88f));
            outline(285, 150, 390, 152, Color(0.92f, 0.78f, 0.26f, 1.0f), 2.0f);
            text("FLAPPY BIRD", kWorldWidth * 0.5f, 172, 34, Color(1.0f, 0.82f, 0.22f, 1.0f), TextAlign::Center, 0.14f);
            text("SPACE / W / UP / LEFT CLICK", kWorldWidth * 0.5f, 224, 18,
                 Color(0.95f, 0.97f, 1.0f, 1.0f), TextAlign::Center);
            text("Fly through the gaps. Every pipe is one point.", kWorldWidth * 0.5f, 258, 15,
                 Color(0.75f, 0.88f, 0.96f, 1.0f), TextAlign::Center);
        }
        else if (state_ == State::GameOver)
        {
            rect(300, 158, 360, 172, Color(0.08f, 0.045f, 0.055f, 0.92f));
            outline(300, 158, 360, 172, Color(0.96f, 0.34f, 0.22f, 1.0f), 2.0f);
            text("GAME OVER", kWorldWidth * 0.5f, 180, 34, Color(1.0f, 0.38f, 0.25f, 1.0f), TextAlign::Center, 0.14f);
            text("SCORE  " + std::to_string(score_) + "    BEST  " + std::to_string(best_score_),
                 kWorldWidth * 0.5f, 232, 20, Color(1.0f, 0.94f, 0.72f, 1.0f), TextAlign::Center);
            text("SPACE / CLICK TO RETRY", kWorldWidth * 0.5f, 280, 17,
                 Color(0.95f, 0.96f, 1.0f, 1.0f), TextAlign::Center);
        }
        else if (paused_)
        {
            rect(370, 190, 220, 82, Color(0.03f, 0.05f, 0.09f, 0.9f));
            text("PAUSED", kWorldWidth * 0.5f, 214, 30, Color(1.0f, 0.90f, 0.35f, 1.0f), TextAlign::Center);
        }
    }
}
