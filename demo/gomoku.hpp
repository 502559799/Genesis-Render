/*
 * Genesis Render - deterministic human-vs-AI Gomoku demo
 */
#ifndef __GENESIS_DEMO_GOMOKU_HPP__
#define __GENESIS_DEMO_GOMOKU_HPP__

#include "foundation_layer/math/math.hpp"
#include "renderer/command_buffer.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace Demo
{
    class GomokuGame
    {
    public:
        static constexpr uint32_t kBoardSize = 15;
        static constexpr float kWorldWidth = 1280.0f;
        static constexpr float kWorldHeight = 720.0f;

        enum class Cell : uint8_t
        {
            Empty = 0,
            Human = 1,
            AI = 2,
        };

        enum class State : uint32_t
        {
            HumanTurn = 0,
            AITurn,
            HumanWon,
            AIWon,
            Draw,
        };

        struct Move
        {
            uint32_t row = 0;
            uint32_t column = 0;
            Cell player = Cell::Empty;
        };

        struct Config
        {
            float ai_delay_seconds = 0.20f;
        };

        GomokuGame();
        explicit GomokuGame(const Config &config);

        void setConfig(const Config &config);
        void restart();
        bool placeHuman(uint32_t row, uint32_t column);
        bool undo();
        void update(float delta_seconds);
        bool runAIImmediately(); // Also used by deterministic tests/replays.
        bool hoverRestart(float x, float y, uint32_t width, uint32_t height);
        void setHover(int row, int column);
        bool screenToBoard(float x, float y, uint32_t width, uint32_t height,
                           uint32_t &row, uint32_t &column) const;
        void render(Genesis::Render::CommandBuffer &commands, uint32_t width, uint32_t height,
                    const std::string &backend = std::string{}) const;

        // Loads a legal replay/debug position without changing session scores.
        // History is intentionally empty; undo becomes available after new moves.
        bool loadPosition(const std::vector<Cell> &cells, State next_turn);
        Cell at(uint32_t row, uint32_t column) const;
        uint32_t moveCount() const { return (uint32_t)board_.size() - emptyCount(); }
        uint32_t emptyCount() const;
        const Config &config() const { return config_; }
        State state() const { return state_; }
        const char *stateName() const;
        const std::vector<Move> &history() const { return history_; }
        const Move *lastMove() const { return last_move_valid_ ? &last_move_ : nullptr; }
        uint32_t humanWins() const { return human_wins_; }
        uint32_t aiWins() const { return ai_wins_; }
        uint32_t draws() const { return draws_; }
        float aiRemainingSeconds() const { return ai_timer_; }
        uint32_t evaluatedMoves() const { return evaluated_moves_; }
        uint32_t evaluatedNodes() const { return evaluated_nodes_; }

        static bool isFive(const std::vector<Cell> &cells, uint32_t row, uint32_t column, Cell player);

    private:
        bool place(uint32_t row, uint32_t column, Cell player);
        bool checkWin(uint32_t row, uint32_t column, Cell player) const;
        void finish(State result);
        int evaluateMove(uint32_t row, uint32_t column, Cell player) const;
        int lineScore(uint32_t row, uint32_t column, Cell player, int dr, int dc) const;
        bool hasNeighbor(uint32_t row, uint32_t column, uint32_t radius) const;
        Move chooseAIMove();

        Config config_;
        std::vector<Cell> board_;
        std::vector<Move> history_;
        State state_ = State::HumanTurn;
        Move last_move_{};
        bool last_move_valid_ = false;
        bool restart_hover_ = false;
        int hover_row_ = -1;
        int hover_column_ = -1;
        float ai_timer_ = 0.0f;
        uint32_t human_wins_ = 0;
        uint32_t ai_wins_ = 0;
        uint32_t draws_ = 0;
        uint32_t evaluated_moves_ = 0;
        mutable uint32_t evaluated_nodes_ = 0;
    };
}

#endif // __GENESIS_DEMO_GOMOKU_HPP__
