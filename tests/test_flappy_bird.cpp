/*
 * Genesis Render - Flappy Bird simulation and rendering regression tests
 */
#include "test_framework.hpp"
#include "test_gpu_utils.hpp"

#include "flappy_bird.hpp"

#include <cmath>
#include <memory>

using namespace Genesis;
using Demo::FlappyBirdGame;

TEST(flappy, flap_gravity_pause_and_restart)
{
    FlappyBirdGame game;
    CHECK(game.state() == FlappyBirdGame::State::Ready);
    CHECK(game.score() == 0);
    CHECK(game.pipes().size() == 4);
    CHECK(game.pipes()[0].x > 0 && game.pipes()[0].x < FlappyBirdGame::kWorldWidth);
    game.flap();
    CHECK(game.state() == FlappyBirdGame::State::Playing);
    CHECK(game.flapCount() == 1);
    CHECK_NEAR(game.birdVelocity(), game.config().flap_velocity, 1e-5);
    game.update(game.config().fixed_step);
    CHECK_NEAR(game.birdVelocity(), game.config().flap_velocity + game.config().gravity * game.config().fixed_step, 1e-4);
    CHECK(game.birdY() < 240.0f);

    game.togglePause();
    CHECK(game.paused());
    const float paused_y = game.birdY();
    game.update(0.25f);
    CHECK_NEAR(game.birdY(), paused_y, 1e-6);
    game.togglePause();
    game.update(game.config().fixed_step);
    CHECK(std::fabs(game.birdY() - paused_y) > 1e-5f);

    game.restart();
    CHECK(game.state() == FlappyBirdGame::State::Ready);
    CHECK(game.score() == 0);
    CHECK(game.flapCount() == 0);
    CHECK(!game.paused());
}

TEST(flappy, fixed_step_is_frame_rate_independent)
{
    FlappyBirdGame a;
    FlappyBirdGame b;
    a.flap();
    b.flap();
    for (uint32_t i = 0; i < 15; ++i) a.update(1.0f / 60.0f);
    for (uint32_t i = 0; i < 30; ++i) b.update(1.0f / 120.0f);
    CHECK(a.state() == FlappyBirdGame::State::Playing);
    CHECK(a.state() == b.state());
    CHECK_NEAR(a.birdY(), b.birdY(), 1e-4);
    CHECK_NEAR(a.birdVelocity(), b.birdVelocity(), 1e-4);
    CHECK(a.score() == b.score());
    CHECK_EQ(a.pipes().size(), b.pipes().size());
    for (size_t i = 0; i < a.pipes().size(); ++i)
        CHECK_NEAR(a.pipes()[i].x, b.pipes()[i].x, 1e-4);
}

TEST(flappy, scoring_collision_best_score_and_retry)
{
    FlappyBirdGame::Config config;
    config.gap_height = 1000.0f; // deterministic open test course
    config.pipe_speed = 500.0f;
    FlappyBirdGame game(config);
    game.flap();
    for (uint32_t i = 0; i < 600 && game.state() == FlappyBirdGame::State::Playing; ++i)
    {
        if (game.birdY() > 260.0f && game.birdVelocity() > 0.0f) game.flap();
        game.update(config.fixed_step);
    }
    CHECK(game.state() == FlappyBirdGame::State::Playing);
    CHECK(game.score() >= 2);
    CHECK(game.bestScore() == game.score());

    const uint32_t best = game.bestScore();
    game.restart();
    CHECK(game.bestScore() == best);
    CHECK(game.score() == 0);
    game.flap();
    for (uint32_t i = 0; i < 600 && game.state() != FlappyBirdGame::State::GameOver; ++i)
        game.update(config.fixed_step);
    CHECK(game.state() == FlappyBirdGame::State::GameOver);
    CHECK(game.bestScore() == best);
    game.flap();
    CHECK(game.state() == FlappyBirdGame::State::Playing);
    CHECK(game.score() == 0);
    CHECK(game.bestScore() == best);
    CHECK(game.flapCount() == 1);
}

TEST(flappy, keyboard_and_mouse_edges_drive_gameplay_contract)
{
    Platform::InputSystem input;
    input.beginFrame();
    SDL_Event event{};
    event.type = SDL_KEYDOWN;
    event.key.keysym.scancode = SDL_SCANCODE_SPACE;
    input.processEvent(event);
    CHECK(input.keyPressed(SDL_SCANCODE_SPACE));
    CHECK(input.spaceDown());
    input.beginFrame();
    CHECK(!input.keyPressed(SDL_SCANCODE_SPACE));
    CHECK(input.spaceDown());
    event.type = SDL_KEYUP;
    input.processEvent(event);
    CHECK(input.keyReleased(SDL_SCANCODE_SPACE));

    event = SDL_Event{};
    event.type = SDL_MOUSEBUTTONDOWN;
    event.button.button = SDL_BUTTON_LEFT;
    input.processEvent(event);
    CHECK(input.mousePressed(0));
    input.beginFrame();
    CHECK(!input.mousePressed(0));
    CHECK(input.leftDown());
    event.type = SDL_MOUSEBUTTONUP;
    input.processEvent(event);
    CHECK(input.mouseReleased(0));
}

TEST(flappy, all_states_emit_backend_neutral_draw_commands)
{
    FlappyBirdGame game;
    Render::CommandBuffer commands("flappy_test");
    game.render(commands, 960, 540, "test-backend");
    CHECK(commands.size() > 100);
    const size_t ready_commands = commands.size();
    commands.clear();
    game.flap();
    game.update(0.25f);
    game.render(commands, 960, 540, "test-backend");
    CHECK(commands.size() > 100);
    CHECK(commands.size() != ready_commands);
    commands.clear();
    game.restart();
    game.render(commands, 1280, 720, "test-backend");
    CHECK(commands.size() == ready_commands);
}

TEST_GPU(flappy, game_renders_and_flap_changes_pixels)
{
    gpu_test::TestEngine te;
    if (!te.init(320, 180, false, false)) { CHECK(false); return; }
    auto commands = std::make_shared<Render::CommandBuffer>("flappy_gpu_test");
    te.engine.render().addCommandBuffer(Render::CameraEvent::Overlay, commands);
    FlappyBirdGame game;
    game.render(*commands, 320, 180, RHI::backendTypeName(gpu_test::g_backend));
    gpu_test::Image ready;
    CHECK(te.capture(ready));
    CHECK(ready.valid());
    CHECK(ready.averageLuminance() > 0.05f);

    commands->clear();
    game.flap();
    game.update(0.25f);
    game.render(*commands, 320, 180, RHI::backendTypeName(gpu_test::g_backend));
    gpu_test::Image playing;
    CHECK(te.capture(playing));
    CHECK(playing.valid());
    CHECK(ready.meanAbsDifference(playing) > 0.001f);
}
