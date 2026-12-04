/*
 * Genesis Render - Gomoku rules, deterministic AI and RHI command drawing
 */
#include "gomoku.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace Demo
{
    namespace
    {
        constexpr float kBoardX = 18.0f;
        constexpr float kBoardY = 18.0f;
        constexpr float kBoardPixels = 504.0f;
        constexpr float kGridOrigin = 46.0f;
        constexpr float kGridSpacing = 32.0f;
        constexpr int kDirections[4][2] = {{1, 0}, {0, 1}, {1, 1}, {1, -1}};

        bool validCell(uint32_t row, uint32_t column)
        {
            return row < GomokuGame::kBoardSize && column < GomokuGame::kBoardSize;
        }

        size_t indexOf(uint32_t row, uint32_t column)
        {
            return (size_t)row * GomokuGame::kBoardSize + column;
        }
    }

    GomokuGame::GomokuGame() : GomokuGame(Config{}) {}

    GomokuGame::GomokuGame(const Config &config) : config_(config)
    {
        setConfig(config_);
    }

    void GomokuGame::setConfig(const Config &config)
    {
        config_ = config;
        if (!std::isfinite(config_.ai_delay_seconds) || config_.ai_delay_seconds < 0.0f)
            config_.ai_delay_seconds = 0.20f;
        restart();
    }

    void GomokuGame::restart()
    {
        board_.assign((size_t)kBoardSize * kBoardSize, Cell::Empty);
        history_.clear();
        state_ = State::HumanTurn;
        last_move_valid_ = false;
        hover_row_ = hover_column_ = -1;
        ai_timer_ = 0.0f;
        evaluated_moves_ = evaluated_nodes_ = 0;
    }

    GomokuGame::Cell GomokuGame::at(uint32_t row, uint32_t column) const
    {
        return validCell(row, column) ? board_[indexOf(row, column)] : Cell::Empty;
    }

    uint32_t GomokuGame::emptyCount() const
    {
        return (uint32_t)std::count(board_.begin(), board_.end(), Cell::Empty);
    }

    const char *GomokuGame::stateName() const
    {
        switch (state_)
        {
        case State::HumanTurn: return "YOUR TURN";
        case State::AITurn: return "AI THINKING";
        case State::HumanWon: return "YOU WIN";
        case State::AIWon: return "AI WINS";
        case State::Draw: return "DRAW";
        }
        return "UNKNOWN";
    }

    bool GomokuGame::isFive(const std::vector<Cell> &cells, uint32_t row, uint32_t column, Cell player)
    {
        if (cells.size() != kBoardSize * kBoardSize || player == Cell::Empty ||
            !validCell(row, column) || cells[indexOf(row, column)] != player)
            return false;
        for (const auto &direction : kDirections)
        {
            uint32_t count = 1;
            for (int sign : {-1, 1})
            {
                int r = (int)row + sign * direction[0];
                int c = (int)column + sign * direction[1];
                while (r >= 0 && c >= 0 && r < (int)kBoardSize && c < (int)kBoardSize &&
                       cells[indexOf((uint32_t)r, (uint32_t)c)] == player)
                {
                    ++count;
                    r += sign * direction[0];
                    c += sign * direction[1];
                }
            }
            if (count >= 5) return true;
        }
        return false;
    }

    bool GomokuGame::checkWin(uint32_t row, uint32_t column, Cell player) const
    {
        return isFive(board_, row, column, player);
    }

    void GomokuGame::finish(State result)
    {
        state_ = result;
        ai_timer_ = 0.0f;
        if (result == State::HumanWon) ++human_wins_;
        else if (result == State::AIWon) ++ai_wins_;
        else if (result == State::Draw) ++draws_;
    }

    bool GomokuGame::place(uint32_t row, uint32_t column, Cell player)
    {
        if (!validCell(row, column) || player == Cell::Empty || at(row, column) != Cell::Empty) return false;
        if ((player == Cell::Human && state_ != State::HumanTurn) ||
            (player == Cell::AI && state_ != State::AITurn))
            return false;
        board_[indexOf(row, column)] = player;
        Move move{row, column, player};
        history_.push_back(move);
        last_move_ = move;
        last_move_valid_ = true;
        hover_row_ = hover_column_ = -1;
        if (checkWin(row, column, player))
            finish(player == Cell::Human ? State::HumanWon : State::AIWon);
        else if (emptyCount() == 0)
            finish(State::Draw);
        else
        {
            state_ = player == Cell::Human ? State::AITurn : State::HumanTurn;
            ai_timer_ = state_ == State::AITurn ? config_.ai_delay_seconds : 0.0f;
        }
        return true;
    }

    bool GomokuGame::placeHuman(uint32_t row, uint32_t column)
    {
        return place(row, column, Cell::Human);
    }

    void GomokuGame::update(float delta_seconds)
    {
        if (state_ != State::AITurn || !std::isfinite(delta_seconds) || delta_seconds < 0.0f) return;
        ai_timer_ -= delta_seconds;
        if (ai_timer_ <= 0.0f) runAIImmediately();
    }

    bool GomokuGame::undo()
    {
        if (history_.empty()) return false;
        if (std::none_of(history_.begin(), history_.end(), [](const Move &move) { return move.player == Cell::Human; }))
            return false;
        if (state_ == State::HumanWon && human_wins_) --human_wins_;
        else if (state_ == State::AIWon && ai_wins_) --ai_wins_;
        else if (state_ == State::Draw && draws_) --draws_;

        bool removed_human = false;
        while (!history_.empty())
        {
            Move move = history_.back();
            history_.pop_back();
            board_[indexOf(move.row, move.column)] = Cell::Empty;
            if (move.player == Cell::Human)
            {
                removed_human = true;
                break;
            }
        }
        if (!removed_human) return false;
        state_ = State::HumanTurn;
        ai_timer_ = 0.0f;
        hover_row_ = hover_column_ = -1;
        last_move_valid_ = !history_.empty();
        if (last_move_valid_) last_move_ = history_.back();
        return true;
    }

    bool GomokuGame::loadPosition(const std::vector<Cell> &cells, State next_turn)
    {
        if (cells.size() != (size_t)kBoardSize * kBoardSize ||
            (next_turn != State::HumanTurn && next_turn != State::AITurn)) return false;
        for (Cell cell : cells)
            if (cell != Cell::Empty && cell != Cell::Human && cell != Cell::AI) return false;
        board_ = cells;
        history_.clear();
        state_ = next_turn;
        ai_timer_ = next_turn == State::AITurn ? config_.ai_delay_seconds : 0.0f;
        last_move_valid_ = false;
        hover_row_ = hover_column_ = -1;
        return true;
    }

    void GomokuGame::setHover(int row, int column)
    {
        if (state_ == State::HumanTurn && row >= 0 && column >= 0 &&
            validCell((uint32_t)row, (uint32_t)column) && at((uint32_t)row, (uint32_t)column) == Cell::Empty)
        {
            hover_row_ = row;
            hover_column_ = column;
        }
        else
        {
            hover_row_ = hover_column_ = -1;
        }
    }

    bool GomokuGame::screenToBoard(float x, float y, uint32_t width, uint32_t height,
                                   uint32_t &row, uint32_t &column) const
    {
        if (!width || !height) return false;
        const float scale = std::min((float)width / kWorldWidth, (float)height / kWorldHeight);
        const float offset_x = ((float)width - kWorldWidth * scale) * 0.5f;
        const float offset_y = ((float)height - kWorldHeight * scale) * 0.5f;
        const float logical_x = (x - offset_x) / scale;
        const float logical_y = (y - offset_y) / scale;
        const int c = (int)std::lround((logical_x - kGridOrigin) / kGridSpacing);
        const int r = (int)std::lround((logical_y - kGridOrigin) / kGridSpacing);
        if (!validCell((uint32_t)r, (uint32_t)c)) return false;
        const float center_x = kGridOrigin + (float)c * kGridSpacing;
        const float center_y = kGridOrigin + (float)r * kGridSpacing;
        if (std::fabs(logical_x - center_x) > kGridSpacing * 0.45f ||
            std::fabs(logical_y - center_y) > kGridSpacing * 0.45f) return false;
        row = (uint32_t)r;
        column = (uint32_t)c;
        return true;
    }

    bool GomokuGame::hasNeighbor(uint32_t row, uint32_t column, uint32_t radius) const
    {
        const int r0 = std::max(0, (int)row - (int)radius);
        const int c0 = std::max(0, (int)column - (int)radius);
        const int r1 = std::min((int)kBoardSize - 1, (int)row + (int)radius);
        const int c1 = std::min((int)kBoardSize - 1, (int)column + (int)radius);
        for (int r = r0; r <= r1; ++r)
            for (int c = c0; c <= c1; ++c)
                if (at((uint32_t)r, (uint32_t)c) != Cell::Empty) return true;
        return false;
    }

    int GomokuGame::lineScore(uint32_t row, uint32_t column, Cell player, int dr, int dc) const
    {
        uint32_t count = 1;
        uint32_t open_ends = 0;
        for (int sign : {-1, 1})
        {
            int r = (int)row + sign * dr;
            int c = (int)column + sign * dc;
            while (r >= 0 && c >= 0 && r < (int)kBoardSize && c < (int)kBoardSize && at((uint32_t)r, (uint32_t)c) == player)
            {
                ++count;
                r += sign * dr;
                c += sign * dc;
            }
            if (r >= 0 && c >= 0 && r < (int)kBoardSize && c < (int)kBoardSize && at((uint32_t)r, (uint32_t)c) == Cell::Empty)
                ++open_ends;
        }
        if (count >= 5) return 100000000;
        int score = 0;
        switch (count)
        {
        case 1: score = 8; break;
        case 2: score = 120; break;
        case 3: score = 5000; break;
        case 4: score = 400000; break;
        default: break;
        }
        if (open_ends == 2) score *= 4;
        else if (open_ends == 0) score /= 8;
        return score;
    }

    int GomokuGame::evaluateMove(uint32_t row, uint32_t column, Cell player) const
    {
        int score = 0;
        for (const auto &direction : kDirections)
        {
            ++evaluated_nodes_;
            score += lineScore(row, column, player, direction[0], direction[1]);
        }
        const int center = (int)kBoardSize / 2;
        score += 64 - std::abs((int)row - center) - std::abs((int)column - center);
        return score;
    }

    GomokuGame::Move GomokuGame::chooseAIMove()
    {
        evaluated_moves_ = evaluated_nodes_ = 0;
        if (emptyCount() == board_.size()) return Move{kBoardSize / 2, kBoardSize / 2, Cell::AI};

        Move best{kBoardSize / 2, kBoardSize / 2, Cell::AI};
        int64_t best_score = std::numeric_limits<int64_t>::min();
        for (uint32_t row = 0; row < kBoardSize; ++row)
        {
            for (uint32_t column = 0; column < kBoardSize; ++column)
            {
                if (at(row, column) != Cell::Empty || !hasNeighbor(row, column, 2)) continue;
                ++evaluated_moves_;
                board_[indexOf(row, column)] = Cell::AI;
                const bool ai_wins = checkWin(row, column, Cell::AI);
                board_[indexOf(row, column)] = Cell::Human;
                const bool human_wins = checkWin(row, column, Cell::Human);
                board_[indexOf(row, column)] = Cell::Empty;
                const int attack = evaluateMove(row, column, Cell::AI);
                const int defense = evaluateMove(row, column, Cell::Human);
                int64_t score = (int64_t)attack + (int64_t)defense * 15 / 16;
                if (human_wins) score = 500000000000ll;
                if (ai_wins) score = 1000000000000ll;
                if (score > best_score)
                {
                    best_score = score;
                    best = Move{row, column, Cell::AI};
                }
            }
        }
        return best;
    }

    bool GomokuGame::runAIImmediately()
    {
        if (state_ != State::AITurn) return false;
        Move move = chooseAIMove();
        ai_timer_ = 0.0f;
        return place(move.row, move.column, Cell::AI);
    }

    void GomokuGame::render(Genesis::Render::CommandBuffer &commands, uint32_t width, uint32_t height,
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
        auto text = [&](const std::string &value, float x, float y, float size, const Color &color,
                        TextAlign align = TextAlign::Left, float outline = 0.06f)
        {
            commands.drawText(value, offset_x + x * scale, offset_y + y * scale, size * scale, color, align,
                              outline, Color(0.02f, 0.025f, 0.035f, 1.0f));
        };
        auto line = [&](float x0, float y0, float x1, float y1, float thickness = 1.0f)
        {
            commands.drawLine2D(Genesis::Math::Vec2(offset_x + x0 * scale, offset_y + y0 * scale),
                                Genesis::Math::Vec2(offset_x + x1 * scale, offset_y + y1 * scale),
                                Color(0.20f, 0.12f, 0.065f, 1.0f), std::max(1.0f, thickness * scale));
        };
        auto disc = [&](float cx, float cy, float radius, const Color &base, const Color &edge)
        {
            const int r = std::max(2, (int)std::ceil(radius));
            for (int y = -r; y <= r; ++y)
            {
                const float half = std::sqrt(std::max(0.0f, radius * radius - (float)(y * y)));
                rect(cx - half, cy + (float)y, half * 2.0f, 1.15f, edge);
            }
            const float inner = std::max(1.0f, radius - 2.0f);
            for (int y = -(int)inner; y <= (int)inner; ++y)
            {
                const float half = std::sqrt(std::max(0.0f, inner * inner - (float)(y * y)));
                rect(cx - half, cy + (float)y, half * 2.0f, 1.15f, base);
            }
            rect(cx - radius * 0.35f, cy - radius * 0.42f, radius * 0.32f, radius * 0.18f,
                 Color(1.0f, 1.0f, 1.0f, base.a * 0.32f));
        };

        commands.drawRect(0, 0, (float)width, (float)height, Color(0.035f, 0.055f, 0.08f, 1.0f));
        rect(0, 0, kWorldWidth, kWorldHeight, Color(0.055f, 0.085f, 0.115f, 1.0f));
        rect(kBoardX, kBoardY, kBoardPixels, kBoardPixels, Color(0.72f, 0.52f, 0.29f, 1.0f));
        commands.drawRectOutline(offset_x + kBoardX * scale, offset_y + kBoardY * scale,
                                 kBoardPixels * scale, kBoardPixels * scale, Color(0.94f, 0.75f, 0.40f, 1.0f),
                                 std::max(1.0f, 3.0f * scale));
        for (uint32_t i = 0; i < kBoardSize; ++i)
        {
            const float p = kGridOrigin + (float)i * kGridSpacing;
            line(kGridOrigin, p, kGridOrigin + 448.0f, p);
            line(p, kGridOrigin, p, kGridOrigin + 448.0f);
        }
        for (uint32_t r : {3u, 7u, 11u})
            for (uint32_t c : {3u, 7u, 11u})
                disc(kGridOrigin + c * kGridSpacing, kGridOrigin + r * kGridSpacing, 4.0f,
                     Color(0.16f, 0.09f, 0.04f, 1.0f), Color(0.16f, 0.09f, 0.04f, 1.0f));

        for (uint32_t row = 0; row < kBoardSize; ++row)
        {
            for (uint32_t column = 0; column < kBoardSize; ++column)
            {
                const Cell cell = at(row, column);
                if (cell == Cell::Empty) continue;
                const float x = kGridOrigin + column * kGridSpacing;
                const float y = kGridOrigin + row * kGridSpacing;
                if (cell == Cell::Human)
                    disc(x, y, 13.5f, Color(0.055f, 0.065f, 0.08f, 1.0f), Color(0.01f, 0.015f, 0.02f, 1.0f));
                else
                    disc(x, y, 13.5f, Color(0.92f, 0.94f, 0.95f, 1.0f), Color(0.28f, 0.31f, 0.35f, 1.0f));
            }
        }
        if (last_move_valid_)
        {
            rect(kGridOrigin + last_move_.column * kGridSpacing - 3,
                 kGridOrigin + last_move_.row * kGridSpacing - 3, 6, 6, Color(0.96f, 0.24f, 0.16f, 1.0f));
        }
        if (hover_row_ >= 0 && hover_column_ >= 0)
            disc(kGridOrigin + hover_column_ * kGridSpacing, kGridOrigin + hover_row_ * kGridSpacing, 13.5f,
                 Color(0.20f, 0.85f, 0.55f, 0.48f), Color(0.10f, 0.45f, 0.28f, 0.65f));

        text("GOMOKU", 548, 30, 42, Color(0.96f, 0.80f, 0.36f, 1.0f));
        text("HUMAN vs AI", 550, 83, 19, Color(0.74f, 0.84f, 0.94f, 1.0f));
        text(stateName(), 548, 124, 28,
             state_ == State::HumanWon ? Color(0.35f, 1.0f, 0.58f, 1.0f)
                                       : (state_ == State::AIWon ? Color(1.0f, 0.42f, 0.32f, 1.0f)
                                                                 : Color(0.95f, 0.95f, 0.90f, 1.0f)));
        text("YOU: BLACK", 550, 178, 18, Color(0.78f, 0.84f, 0.90f, 1.0f));
        text("AI: WHITE", 550, 207, 18, Color(0.92f, 0.94f, 0.96f, 1.0f));
        text("SCORE  " + std::to_string(human_wins_) + " : " + std::to_string(ai_wins_) +
             "    DRAWS " + std::to_string(draws_), 550, 248, 17, Color(0.96f, 0.82f, 0.43f, 1.0f));
        text("MOVES " + std::to_string(moveCount()), 550, 282, 16, Color(0.68f, 0.80f, 0.90f, 1.0f));
        text("AI EVALUATIONS " + std::to_string(evaluated_moves_) + " / " + std::to_string(evaluated_nodes_),
             550, 308, 14, Color(0.60f, 0.73f, 0.84f, 1.0f));
        if (state_ == State::AITurn)
            text("Thinking " + std::to_string(std::max(0.0f, ai_timer_)).substr(0, 4) + " s", 550, 342, 16,
                 Color(0.62f, 0.85f, 1.0f, 1.0f));
        text("Click an intersection to place BLACK", 550, 382, 16, Color(0.85f, 0.91f, 0.98f, 1.0f));
        text("R: restart    U: undo one round", 550, 411, 16, Color(0.85f, 0.91f, 0.98f, 1.0f));
        text("Five in any direction wins", 550, 440, 15, Color(0.68f, 0.78f, 0.88f, 1.0f));
        if (!backend.empty())
            text(backend + "  |  shared CommandBuffer / RHI", 550, 492, 13, Color(0.63f, 0.76f, 0.88f, 1.0f));
    }
}
