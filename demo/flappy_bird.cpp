/*
 * Genesis Render - deterministic Flappy Bird simulation and RHI command drawing
 */
#include "flappy_bird.hpp"
#include "game_canvas.hpp"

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
        config_.pipe_width = positive(config.pipe_width, 66.0f);
        config_.pipe_spacing = std::max(config.pipe_width + 80.0f, positive(config.pipe_spacing, 320.0f));
        config_.gap_height = std::max(32.0f, positive(config.gap_height, 168.0f));
        config_.ground_height = std::clamp(positive(config.ground_height, 72.0f), 24.0f, kWorldHeight * 0.4f);
        config_.fixed_step = std::clamp(positive(config.fixed_step, 1.0f / 120.0f), 1.0f / 1000.0f, 1.0f / 20.0f);
        restart();
    }

    void FlappyBirdGame::restart()
    {
        state_ = State::Ready;
        bird_y_ = 247.5f;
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
            spawnPipe(kWorldWidth + 30.0f + (float)i * config_.pipe_spacing);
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
            bird_y_ = 247.5f + std::sin(elapsed_ * 3.0f) * 8.0f;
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

    void FlappyBirdGame::render(Genesis::Render::CommandBuffer &cb, uint32_t width, uint32_t height,
                                const std::string &) const
    {
        using namespace Genesis;
        if (!width || !height) return;
        const GameCanvas canvas(cb, width, height);
        auto circle = [&](float x, float y, float radius, const Math::Color &color)
        {
            canvas.circle(x, y, radius, color, 4.0f);
        };

        constexpr float kLogicalWidth = 1280.0f, kLogicalHeight = 720.0f;
        constexpr float units = kLogicalWidth / kWorldWidth;
        const float ground = groundY() * units;
        const float pipeWidth = config_.pipe_width * units;
        const float bx = birdX() * units, by = bird_y_ * units;
        const float scroll = play_time_ * config_.pipe_speed * units;
        // Letterbox / full-target clear.
        cb.drawRect(0, 0, width, height, Math::Color(0.015f, 0.02f, 0.035f, 1.0f));

        // Sky gradient (banded rectangles keep the scene identical on all APIs).
        const Math::Color sky_top(0.16f, 0.43f, 0.72f, 1.0f);
        const Math::Color sky_bottom(0.62f, 0.83f, 0.94f, 1.0f);
        constexpr int kSkyBands = 22;
        for (int i = 0; i < kSkyBands; ++i)
        {
            const float t = (float)i / (float)(kSkyBands - 1);
            canvas.rect(0, ground * i / kSkyBands, kLogicalWidth,
                 ground / kSkyBands + 1.0f, lerpColor(sky_top, sky_bottom, t));
        }

        // Sun and parallax clouds.
        circle(1060, 128, 58, Math::Color(1.0f, 0.93f, 0.62f, 0.85f));
        for (int i = 0; i < 6; ++i)
        {
            const float span = kLogicalWidth + 360.0f;
            float cx = std::fmod((float)i * 285.0f + 90.0f - (elapsed_ * 10.0f), span);
            if (cx < 0) cx += span;
            cx -= 180.0f;
            const float cy = 110.0f + (float)(i % 3) * 72.0f;
            circle(cx, cy, 28, Math::Color(1, 1, 1, 0.72f));
            circle(cx + 30, cy + 6, 22, Math::Color(1, 1, 1, 0.72f));
            circle(cx - 30, cy + 8, 19, Math::Color(1, 1, 1, 0.72f));
            canvas.rect(cx - 48, cy + 4, 96, 18, Math::Color(1, 1, 1, 0.72f));
        }

        // Distant city silhouette.
        for (int i = 0; i < 18; ++i)
        {
            const float spacing = 92.0f;
            const float span = spacing * 18.0f;
            float bx = std::fmod((float)i * spacing - scroll * 0.16f, span);
            if (bx < 0) bx += span;
            bx -= spacing;
            const float bh = 55.0f + (float)((i * 47) % 115);
            canvas.rect(bx, ground - bh, 66.0f, bh, Math::Color(0.25f, 0.43f, 0.52f, 0.42f));
            canvas.rect(bx + 10, ground - bh + 14, 8, 10, Math::Color(0.85f, 0.92f, 0.75f, 0.25f));
            canvas.rect(bx + 30, ground - bh + 14, 8, 10, Math::Color(0.85f, 0.92f, 0.75f, 0.22f));
        }

        // Pipes.
        const float gap = config_.gap_height * units;
        for (const Pipe &pipe : pipes_)
        {
            const float px = pipe.x * units;
            const float gap_top = pipe.gap_center * units - gap * 0.5f;
            const float gap_bottom = pipe.gap_center * units + gap * 0.5f;
            auto draw_pipe = [&](float py, float ph, bool top)
            {
                if (ph <= 0) return;
                const Math::Color outline(0.045f, 0.20f, 0.075f, 1.0f);
                const Math::Color body(0.18f, 0.66f, 0.27f, 1.0f);
                const Math::Color light(0.43f, 0.84f, 0.42f, 1.0f);
                const Math::Color dark(0.10f, 0.43f, 0.18f, 1.0f);
                canvas.rect(px - 3, py, pipeWidth + 6, ph, outline);
                canvas.rect(px, py, pipeWidth, ph, body);
                canvas.rect(px + 10, py, 13, ph, light);
                canvas.rect(px + pipeWidth - 18, py, 10, ph, dark);

                const float cap_h = 30.0f;
                const float cap_y = top ? gap_top - cap_h : gap_bottom;
                canvas.rect(px - 9, cap_y, pipeWidth + 18, cap_h, outline);
                canvas.rect(px - 6, cap_y + 3, pipeWidth + 12, cap_h - 6, body);
                canvas.rect(px + 2, cap_y + 5, 12, cap_h - 10, light);
            };
            draw_pipe(0, gap_top, true);
            draw_pipe(gap_bottom, ground - gap_bottom, false);
        }

        // Ground with moving stripes.
        canvas.rect(0, ground, kLogicalWidth, kLogicalHeight - ground, Math::Color(0.55f, 0.36f, 0.20f, 1.0f));
        canvas.rect(0, ground, kLogicalWidth, 20, Math::Color(0.30f, 0.72f, 0.25f, 1.0f));
        canvas.rect(0, ground + 18, kLogicalWidth, 7, Math::Color(0.16f, 0.46f, 0.16f, 1.0f));
        for (int i = -1; i < 16; ++i)
        {
            float sx = std::fmod((float)i * 92.0f - scroll, kLogicalWidth + 120.0f);
            if (sx < -100) sx += kLogicalWidth + 120;
            canvas.rect(sx, ground + 38, 46, 10, Math::Color(0.42f, 0.27f, 0.15f, 0.65f));
            canvas.rect(sx + 20, ground + 62, 58, 8, Math::Color(0.68f, 0.47f, 0.27f, 0.55f));
        }

        // Bird: layered circles and rectangles, no texture dependency.
        const float wing = std::sin(elapsed_ * (state_ == State::Playing ? 18.0f : 8.0f)) * 5.0f;
        circle(bx, by + 2, 27, Math::Color(0.72f, 0.43f, 0.05f, 1.0f));
        circle(bx, by, 25, Math::Color(1.0f, 0.78f, 0.16f, 1.0f));
        circle(bx - 5, by + 7, 15, Math::Color(1.0f, 0.91f, 0.48f, 1.0f));
        circle(bx - 10, by + wing, 11, Math::Color(0.96f, 0.66f, 0.12f, 1.0f));
        circle(bx + 13, by - 9, 9, Math::Color(1, 1, 1, 1));
        circle(bx + 16, by - 9, 4, Math::Color(0.05f, 0.06f, 0.09f, 1.0f));
        canvas.rect(bx + 20, by - 2, 18, 10, Math::Color(0.95f, 0.36f, 0.08f, 1.0f));
        canvas.rect(bx + 20, by + 5, 15, 4, Math::Color(0.72f, 0.22f, 0.04f, 1.0f));

        // Score and HUD.
        char score_text[32];
        std::snprintf(score_text, sizeof(score_text), "%u", score_);
        canvas.text(score_text, kLogicalWidth * 0.5f, 42, 66, Math::Color(1, 1, 1, 1),
             Text::TextAlign::Center, 0.32f);
        canvas.text("BEST " + std::to_string(best_score_), kLogicalWidth - 34, 34, 20,
             Math::Color(1, 1, 1, 0.92f), Text::TextAlign::Right, 0.12f);
        if (paused_)
            canvas.text("PAUSED", 34, 34, 18, Math::Color(0.95f, 0.98f, 1.0f, 0.85f),
                 Text::TextAlign::Left, 0.1f);

        if (state_ == State::Ready)
        {
            canvas.rect(0, 0, kLogicalWidth, kLogicalHeight, Math::Color(0.02f, 0.06f, 0.12f, 0.18f));
            canvas.text("FLAPPY GENESIS", kLogicalWidth * 0.5f, 168, 62,
                 Math::Color(1.0f, 0.94f, 0.55f, 1.0f), Text::TextAlign::Center, 0.38f);
            canvas.text("SPACE / CLICK TO FLAP", kLogicalWidth * 0.5f, 258, 27,
                 Math::Color(1, 1, 1, 0.96f), Text::TextAlign::Center, 0.18f);
            canvas.text("Fly through the pipes.  Every gap is one point.", kLogicalWidth * 0.5f, 302, 19,
                 Math::Color(0.92f, 0.96f, 1.0f, 0.9f), Text::TextAlign::Center, 0.08f);
        }
        else if (state_ == State::GameOver)
        {
            canvas.rect(0, 0, kLogicalWidth, kLogicalHeight, Math::Color(0.02f, 0.03f, 0.06f, 0.48f));
            const float panel_w = 540;
            const float panel_h = 330;
            const float px = (kLogicalWidth - panel_w) * 0.5f;
            const float py = 180;
            canvas.rect(px - 6, py - 6, panel_w + 12, panel_h + 12, Math::Color(0.04f, 0.08f, 0.12f, 0.95f));
            canvas.rect(px, py, panel_w, panel_h, Math::Color(0.12f, 0.20f, 0.27f, 0.96f));
            canvas.text("GAME OVER", kLogicalWidth * 0.5f, py + 34, 48,
                 Math::Color(1.0f, 0.62f, 0.38f, 1.0f), Text::TextAlign::Center, 0.25f);
            canvas.text("SCORE  " + std::to_string(score_), kLogicalWidth * 0.5f, py + 126, 32,
                 Math::Color(1, 1, 1, 1), Text::TextAlign::Center, 0.12f);
            canvas.text("BEST   " + std::to_string(best_score_), kLogicalWidth * 0.5f, py + 174, 26,
                 Math::Color(0.95f, 0.88f, 0.55f, 1), Text::TextAlign::Center, 0.1f);
            canvas.text("SPACE / CLICK TO RESTART", kLogicalWidth * 0.5f, py + 246, 22,
                 Math::Color(0.78f, 0.92f, 1.0f, 0.95f), Text::TextAlign::Center, 0.1f);
        }

        canvas.text("SPACE / LEFT CLICK  flap     P  pause     R  restart", 34, ground + 30, 18,
             Math::Color(1.0f, 0.96f, 0.86f, 0.92f), Text::TextAlign::Left, 0.1f);
    }
} // namespace Demo
