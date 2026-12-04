/*
 * Genesis Render - Gomoku rules, tactical AI and rendering regression tests
 */
#include "test_framework.hpp"
#include "test_gpu_utils.hpp"

#include "gomoku.hpp"

#include <memory>
#include <vector>

using namespace Genesis;
using Demo::GomokuGame;
using Board = std::vector<GomokuGame::Cell>;

namespace
{
    Board emptyBoard()
    {
        return Board((size_t)GomokuGame::kBoardSize * GomokuGame::kBoardSize, GomokuGame::Cell::Empty);
    }

    void set(Board &board, uint32_t row, uint32_t column, GomokuGame::Cell player)
    {
        board[(size_t)row * GomokuGame::kBoardSize + column] = player;
    }
}

TEST(gomoku, human_turn_ai_delay_and_undo_round)
{
    GomokuGame::Config config;
    config.ai_delay_seconds = 0.25f;
    GomokuGame game(config);
    CHECK(game.state() == GomokuGame::State::HumanTurn);
    CHECK(game.moveCount() == 0);
    CHECK(game.placeHuman(7, 7));
    CHECK(game.state() == GomokuGame::State::AITurn);
    CHECK(!game.placeHuman(6, 6));
    game.update(0.10f);
    CHECK(game.moveCount() == 1);
    game.update(0.15f);
    CHECK(game.moveCount() == 2);
    CHECK(game.state() == GomokuGame::State::HumanTurn);
    CHECK(game.history().size() == 2);
    CHECK(game.evaluatedMoves() > 0);
    CHECK(game.evaluatedNodes() >= game.evaluatedMoves());
    CHECK(game.undo());
    CHECK(game.moveCount() == 0);
    CHECK(game.state() == GomokuGame::State::HumanTurn);
    CHECK(!game.undo());
}

TEST(gomoku, detects_five_in_all_directions_and_preserves_session_score)
{
    const int directions[4][2] = {{1, 0}, {0, 1}, {1, 1}, {1, -1}};
    for (const auto &direction : directions)
    {
        GomokuGame game;
        Board board = emptyBoard();
        const int start_column = direction[1] < 0 ? 6 : 2;
        for (int i = 0; i < 4; ++i)
            set(board, 2 + i * direction[0], start_column + i * direction[1], GomokuGame::Cell::Human);
        CHECK(game.loadPosition(board, GomokuGame::State::HumanTurn));
        CHECK(game.placeHuman(2 + 4 * direction[0], start_column + 4 * direction[1]));
        CHECK(game.state() == GomokuGame::State::HumanWon);
        CHECK(game.humanWins() == 1);
        game.restart();
        CHECK(game.humanWins() == 1);
        CHECK(game.moveCount() == 0);
    }
}

TEST(gomoku, ai_wins_and_blocks_immediate_human_win)
{
    GomokuGame::Config config;
    config.ai_delay_seconds = 0.0f;
    GomokuGame center(config);
    CHECK(center.loadPosition(emptyBoard(), GomokuGame::State::AITurn));
    CHECK(center.runAIImmediately());
    CHECK(center.at(7, 7) == GomokuGame::Cell::AI);

    GomokuGame winning(config);
    Board ai_four = emptyBoard();
    for (uint32_t c = 3; c <= 6; ++c) set(ai_four, 7, c, GomokuGame::Cell::AI);
    CHECK(winning.loadPosition(ai_four, GomokuGame::State::AITurn));
    CHECK(winning.runAIImmediately());
    CHECK(winning.state() == GomokuGame::State::AIWon);
    CHECK(winning.at(7, 2) == GomokuGame::Cell::AI || winning.at(7, 7) == GomokuGame::Cell::AI);
    CHECK(winning.aiWins() == 1);

    GomokuGame blocking(config);
    Board human_four = emptyBoard();
    for (uint32_t c = 3; c <= 6; ++c) set(human_four, 7, c, GomokuGame::Cell::Human);
    CHECK(blocking.loadPosition(human_four, GomokuGame::State::AITurn));
    CHECK(blocking.runAIImmediately());
    CHECK(blocking.state() == GomokuGame::State::HumanTurn);
    CHECK(blocking.at(7, 2) == GomokuGame::Cell::AI || blocking.at(7, 7) == GomokuGame::Cell::AI);
    CHECK(blocking.humanWins() == 0);
}

TEST(gomoku, full_board_draw_and_undo_adjust_score)
{
    Board board = emptyBoard();
    for (uint32_t r = 0; r < GomokuGame::kBoardSize; ++r)
        for (uint32_t c = 0; c < GomokuGame::kBoardSize; ++c)
            set(board, r, c, ((r + 2 * c) % 4 < 2) ? GomokuGame::Cell::Human : GomokuGame::Cell::AI);
    set(board, 0, 0, GomokuGame::Cell::Empty);
    bool unexpected_five = false;
    for (uint32_t r = 0; r < GomokuGame::kBoardSize; ++r)
        for (uint32_t c = 0; c < GomokuGame::kBoardSize; ++c)
            if (board[(size_t)r * GomokuGame::kBoardSize + c] != GomokuGame::Cell::Empty &&
                GomokuGame::isFive(board, r, c, board[(size_t)r * GomokuGame::kBoardSize + c]))
                unexpected_five = true;
    CHECK(!unexpected_five);
    GomokuGame game;
    CHECK(game.loadPosition(board, GomokuGame::State::HumanTurn));
    CHECK(game.placeHuman(0, 0));
    CHECK(game.state() == GomokuGame::State::Draw);
    CHECK(game.draws() == 1);
    CHECK(game.undo());
    CHECK(game.draws() == 0);
    CHECK(game.at(0, 0) == GomokuGame::Cell::Empty);
    CHECK(game.state() == GomokuGame::State::HumanTurn);
}

TEST(gomoku, mouse_mapping_and_invalid_positions)
{
    GomokuGame game;
    uint32_t row = 99, column = 99;
    CHECK(game.screenToBoard(105, 69, 960, 540, row, column));
    CHECK(row == 0 && column == 0);
    CHECK(game.screenToBoard(504, 468, 960, 540, row, column));
    CHECK(row == 14 && column == 14);
    CHECK(!game.screenToBoard(0, 0, 960, 540, row, column));
    CHECK(game.hoverRestart(720, 454, 960, 540));
    CHECK(!game.hoverRestart(720, 454, 1280, 540));
    Board invalid(3, GomokuGame::Cell::Empty);
    CHECK(!game.loadPosition(invalid, GomokuGame::State::HumanTurn));
    CHECK(!game.loadPosition(emptyBoard(), GomokuGame::State::Draw));
}

TEST(gomoku, board_and_ai_moves_emit_shared_draw_commands)
{
    GomokuGame game;
    Render::CommandBuffer commands("gomoku_test");
    game.render(commands, 960, 540, "test-backend");
    const size_t initial = commands.size();
    CHECK(initial > 100);
    commands.clear();
    CHECK(game.placeHuman(7, 7));
    CHECK(game.runAIImmediately());
    game.render(commands, 960, 540, "test-backend");
    CHECK(commands.size() > initial);
    commands.clear();
    game.restart();
    game.render(commands, 1280, 720, "test-backend");
    CHECK(commands.size() == initial);
}

TEST_GPU(gomoku, human_and_ai_moves_change_rendered_pixels)
{
    gpu_test::TestEngine te;
    if (!te.init(320, 180, false, false)) { CHECK(false); return; }
    auto commands = std::make_shared<Render::CommandBuffer>("gomoku_gpu_test");
    te.engine.render().addCommandBuffer(Render::CameraEvent::Overlay, commands);
    GomokuGame game;
    game.render(*commands, 320, 180, RHI::backendTypeName(gpu_test::g_backend));
    gpu_test::Image initial;
    CHECK(te.capture(initial));
    CHECK(initial.valid());
    CHECK(initial.averageLuminance() > 0.05f);

    commands->clear();
    CHECK(game.placeHuman(6, 6));
    CHECK(game.runAIImmediately());
    game.render(*commands, 320, 180, RHI::backendTypeName(gpu_test::g_backend));
    gpu_test::Image played;
    CHECK(te.capture(played));
    CHECK(played.valid());
    CHECK(initial.meanAbsDifference(played) > 0.00001f);
    // Sample inside the black stone, clear of the grid line and highlight.
    const size_t probe = ((size_t)82 * 320 + 93) * 4;
    CHECK(played.rgba[probe] < 40 && played.rgba[probe + 1] < 40 && played.rgba[probe + 2] < 40);
    CHECK(initial.rgba[probe] > played.rgba[probe] + 20);
}
