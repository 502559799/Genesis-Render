/*
 * Genesis Render - Gomoku rules, deterministic AI and RHI command drawing
 */
#include "gomoku.hpp"
#include "game_canvas.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace Demo
{
    namespace
    {
        constexpr float kBoardX = 92.0f;
        constexpr float kBoardY = 44.0f;
        constexpr float kBoardW = 628.0f;
        constexpr float kBoardH = 632.0f;
        constexpr float kGridX = 140.0f;
        constexpr float kGridY = 92.0f;
        constexpr float kCell = 38.0f;
        constexpr float kPanelX = 760.0f;
        constexpr float kPanelY = 58.0f;
        constexpr float kPanelW = 468.0f;
        constexpr float kPanelH = 604.0f;
        constexpr float kRestartX = 820.0f;
        constexpr float kRestartY = 574.0f;
        constexpr float kRestartW = 348.0f;
        constexpr float kRestartH = 54.0f;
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
        const GameViewport view(width, height);
        const float logical_x = (x - view.left) / view.scale;
        const float logical_y = (y - view.top) / view.scale;
        const int c = (int)std::lround((logical_x - kGridX) / kCell);
        const int r = (int)std::lround((logical_y - kGridY) / kCell);
        if (!validCell((uint32_t)r, (uint32_t)c)) return false;
        const float center_x = kGridX + (float)c * kCell;
        const float center_y = kGridY + (float)r * kCell;
        if (std::fabs(logical_x - center_x) > kCell * 0.45f ||
            std::fabs(logical_y - center_y) > kCell * 0.45f) return false;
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

    bool GomokuGame::hoverRestart(float x, float y, uint32_t width, uint32_t height)
    {
        const GameViewport view(width, height);
        restart_hover_ = width && height && x >= view.left + kRestartX * view.scale &&
            x < view.left + (kRestartX + kRestartW) * view.scale &&
            y >= view.top + kRestartY * view.scale && y < view.top + (kRestartY + kRestartH) * view.scale;
        return restart_hover_;
    }

    void GomokuGame::render(Genesis::Render::CommandBuffer &cb, uint32_t width, uint32_t height,
                                const std::string &) const
    {
        using namespace Genesis;
        if (!width || !height) return;
        const GameCanvas canvas(cb, width, height);
        auto circle = [&](float x, float y, float radius, const Math::Color &color)
        {
            canvas.circle(x, y, radius, color, 3.0f);
        };

        cb.drawRect(0, 0, width, height, Math::Color(0.025f, 0.035f, 0.055f, 1.0f));

        // Subtle background bands.
        for (int i = 0; i < 14; ++i)
        {
            const float t = i / 13.0f;
            canvas.rect(0, 720.0f * i / 14.0f, 1280, 720.0f / 14.0f + 1,
                 lerpColor(Math::Color(0.055f, 0.085f, 0.13f, 1),
                           Math::Color(0.025f, 0.04f, 0.065f, 1), t));
        }

        // Board shadow and wood.
        canvas.rect(kBoardX + 8, kBoardY + 10, kBoardW, kBoardH, Math::Color(0, 0, 0, 0.35f));
        canvas.rect(kBoardX, kBoardY, kBoardW, kBoardH, Math::Color(0.36f, 0.20f, 0.09f, 1));
        constexpr int kWoodBands = 16;
        for (int i = 0; i < kWoodBands; ++i)
        {
            const float t = (float)i / (kWoodBands - 1);
            canvas.rect(kBoardX + 5, kBoardY + 5 + (kBoardH - 10) * i / kWoodBands,
                 kBoardW - 10, (kBoardH - 10) / kWoodBands + 1,
                 lerpColor(Math::Color(0.76f, 0.53f, 0.27f, 1),
                           Math::Color(0.66f, 0.43f, 0.20f, 1), t));
        }
        canvas.rect(kBoardX + 5, kBoardY + 5, kBoardW - 10, 4, Math::Color(0.91f, 0.70f, 0.40f, 0.75f));

        // Grid.
        const float grid_end_x = kGridX + 14 * kCell;
        const float grid_end_y = kGridY + 14 * kCell;
        const Math::Color line(0.16f, 0.09f, 0.035f, 0.92f);
        const float stroke = std::max(1.4f, 1.0f / canvas.scale);
        for (int i = 0; i < kBoardSize; ++i)
        {
            const float px = kGridX + i * kCell;
            const float py = kGridY + i * kCell;
            canvas.rect(px - stroke * 0.5f, kGridY, stroke, grid_end_y - kGridY, line);
            canvas.rect(kGridX, py - stroke * 0.5f, grid_end_x - kGridX, stroke, line);
        }
        for (const auto &star : {Move{3, 3}, Move{3, 11}, Move{11, 3}, Move{11, 11}, Move{7, 7}})
            circle(kGridX + star.column * kCell, kGridY + star.row * kCell, 4.2f, line);

        // Coordinates (columns skip I, as in standard Go notation).
        const char *letters = "ABCDEFGHJKLMNOPQ";
        for (int i = 0; i < kBoardSize; ++i)
        {
            char col_label[2] = {letters[i], '\0'};
            canvas.text(col_label, kGridX + i * kCell, grid_end_y + 16, 13,
                 Math::Color(0.20f, 0.11f, 0.045f, 0.9f), Text::TextAlign::Center, 0.0f);
            char row_label[8];
            std::snprintf(row_label, sizeof(row_label), "%d", i + 1);
            canvas.text(row_label, kGridX - 22, kGridY + i * kCell - 7, 13,
                 Math::Color(0.20f, 0.11f, 0.045f, 0.9f), Text::TextAlign::Center, 0.0f);
        }

        // Winning-line highlight behind stones.
        if (last_move_valid_ && (state_ == State::AIWon || state_ == State::HumanWon))
        {
            for (const auto &direction : kDirections)
            {
                const int dr = direction[0], dc = direction[1];
                int first = 0, last = 0;
                auto sameStone = [&](int offset) {
                    return at(int(last_move_.row) + dr * offset, int(last_move_.column) + dc * offset) == last_move_.player;
                };
                while (sameStone(first - 1)) --first;
                while (sameStone(last + 1)) ++last;
                if (last - first + 1 < 5) continue;
                for (int i = first; i <= last; ++i)
                    circle(kGridX + (int(last_move_.column) + dc * i) * kCell,
                           kGridY + (int(last_move_.row) + dr * i) * kCell, 21,
                           Math::Color(0.95f, 0.22f, 0.12f, 0.38f));
            }
        }

        // Stones.
        for (int r = 0; r < kBoardSize; ++r)
        {
            for (int c = 0; c < kBoardSize; ++c)
            {
                const Cell value = at(r, c);
                if (value == Cell::Empty) continue;
                const float cx = kGridX + c * kCell;
                const float cy = kGridY + r * kCell;
                circle(cx + 2.5f, cy + 3.5f, 17, Math::Color(0, 0, 0, 0.28f));
                if (value == Cell::Human)
                {
                    circle(cx, cy, 17, Math::Color(0.025f, 0.03f, 0.04f, 1));
                    circle(cx - 2, cy - 3, 12, Math::Color(0.10f, 0.12f, 0.15f, 1));
                    circle(cx - 6, cy - 7, 4, Math::Color(0.42f, 0.46f, 0.52f, 0.75f));
                }
                else
                {
                    circle(cx, cy, 17, Math::Color(0.42f, 0.43f, 0.45f, 1));
                    circle(cx, cy - 1, 15, Math::Color(0.94f, 0.94f, 0.91f, 1));
                    circle(cx - 4, cy - 6, 6, Math::Color(1, 1, 1, 0.95f));
                }
            }
        }

        // Last-move marker.
        if (last_move_valid_)
        {
            const float cx = kGridX + last_move_.column * kCell;
            const float cy = kGridY + last_move_.row * kCell;
            circle(cx, cy, 4.2f, Math::Color(0.92f, 0.16f, 0.10f, 1));
        }

        // Hover ghost.
        if (hover_row_ >= 0 && hover_column_ >= 0 && state_ == State::HumanTurn && at(hover_row_, hover_column_) == Cell::Empty)
        {
            circle(kGridX + hover_column_ * kCell, kGridY + hover_row_ * kCell, 16,
                   Math::Color(0.05f, 0.06f, 0.08f, 0.32f));
        }

        // Side panel.
        canvas.rect(kPanelX + 6, kPanelY + 8, kPanelW, kPanelH, Math::Color(0, 0, 0, 0.32f));
        canvas.rect(kPanelX, kPanelY, kPanelW, kPanelH, Math::Color(0.075f, 0.105f, 0.145f, 0.97f));
        canvas.rect(kPanelX, kPanelY, kPanelW, 4, Math::Color(0.36f, 0.68f, 0.92f, 0.9f));

        canvas.text("GOMOKU", kPanelX + 34, kPanelY + 34, 46, Math::Color(0.94f, 0.97f, 1.0f, 1),
             Text::TextAlign::Left, 0.18f);
        canvas.text("FIVE IN A ROW", kPanelX + 36, kPanelY + 92, 17,
             Math::Color(0.48f, 0.72f, 0.90f, 1));

        std::string status;
        Math::Color status_color(1, 1, 1, 1);
        if (state_ == State::HumanWon)
        {
            status = "YOU WIN!";
            status_color = Math::Color(0.48f, 0.95f, 0.62f, 1);
        }
        else if (state_ == State::AIWon)
        {
            status = "AI WINS";
            status_color = Math::Color(1.0f, 0.55f, 0.42f, 1);
        }
        else if (state_ == State::Draw)
        {
            status = "DRAW";
            status_color = Math::Color(0.95f, 0.82f, 0.45f, 1);
        }
        else if (state_ == State::AITurn)
        {
            const int dots = 1 + ((int)((config_.ai_delay_seconds - ai_timer_) * 3.0f) % 3);
            status = "AI THINKING";
            status.append(dots, '.');
            status_color = Math::Color(0.72f, 0.82f, 0.94f, 1);
        }
        else
        {
            status = "YOUR TURN";
            status_color = Math::Color(0.55f, 0.88f, 1.0f, 1);
        }
        canvas.text(status, kPanelX + 36, kPanelY + 146, 28, status_color,
             Text::TextAlign::Left, 0.12f);

        // Turn stones.
        circle(kPanelX + 52, kPanelY + 205, 15, Math::Color(0.02f, 0.025f, 0.035f, 1));
        canvas.text("YOU (BLACK)", kPanelX + 80, kPanelY + 193, 19,
             Math::Color(0.86f, 0.90f, 0.95f, 1));
        circle(kPanelX + 52, kPanelY + 245, 15, Math::Color(0.94f, 0.94f, 0.91f, 1));
        canvas.text("AI (WHITE)", kPanelX + 80, kPanelY + 233, 19,
             Math::Color(0.86f, 0.90f, 0.95f, 1));

        char score[128];
        std::snprintf(score, sizeof(score), "YOU %u    AI %u    DRAW %u",
                      human_wins_, ai_wins_, draws_);
        canvas.text(score, kPanelX + 36, kPanelY + 292, 21,
             Math::Color(0.95f, 0.86f, 0.58f, 1));
        char moves[64];
        std::snprintf(moves, sizeof(moves), "moves: %u / 225", moveCount());
        canvas.text(moves, kPanelX + 36, kPanelY + 330, 17,
             Math::Color(0.62f, 0.72f, 0.82f, 1));

        canvas.text("RULES", kPanelX + 36, kPanelY + 382, 16,
             Math::Color(0.48f, 0.72f, 0.90f, 1));
        canvas.text("Click an intersection to place a stone.", kPanelX + 36, kPanelY + 410, 16,
             Math::Color(0.78f, 0.84f, 0.90f, 1));
        canvas.text("Connect five horizontally, vertically", kPanelX + 36, kPanelY + 436, 16,
             Math::Color(0.78f, 0.84f, 0.90f, 1));
        canvas.text("or diagonally before the AI does.", kPanelX + 36, kPanelY + 462, 16,
             Math::Color(0.78f, 0.84f, 0.90f, 1));
        canvas.text("R: restart match   U: undo", kPanelX + 36, kPanelY + 486, 14,
             Math::Color(0.58f, 0.68f, 0.78f, 1));

        // Restart button.
        const Math::Color button = restart_hover_
                                       ? Math::Color(0.24f, 0.52f, 0.74f, 1)
                                       : Math::Color(0.16f, 0.34f, 0.50f, 1);
        canvas.rect(kRestartX, kRestartY, kRestartW, kRestartH, Math::Color(0.03f, 0.07f, 0.11f, 1));
        canvas.rect(kRestartX + 3, kRestartY + 3, kRestartW - 6, kRestartH - 6, button);
        canvas.text("RESTART  (R)", kRestartX + kRestartW * 0.5f, kRestartY + 16, 22,
             Math::Color(1, 1, 1, 1), Text::TextAlign::Center, 0.08f);
    }
} // namespace Demo
