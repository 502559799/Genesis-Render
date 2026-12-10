/*
 * Genesis Render Editor - Bottom Dock Panels
 */
#ifndef __GENESIS_EDITOR_UI_BOTTOM_PANELS_HPP__
#define __GENESIS_EDITOR_UI_BOTTOM_PANELS_HPP__

#include "ai/ai_scene_generator.hpp"
#include "editor/core/selection_manager.hpp"
#include "editor/core/undo_redo_manager.hpp"
#include "engine/engine.hpp"

#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Editor
    {
        enum class LogSeverity
        {
            Info = 0,
            Success,
            Warning,
            Error
        };

        struct EditorLogEntry
        {
            LogSeverity severity = LogSeverity::Info;
            std::string timestamp;
            std::string message;
        };

        class BottomPanels
        {
        public:
            void initialize(Engine *engine, SelectionManager *selection, UndoRedoManager *undo_redo);
            void shutdown();

            void setAssetRoot(const std::string &root) { asset_root_ = root; }
            void tick(float dt, bool simulation_playing);
            void draw(bool &io_simulation_playing, std::function<void()> on_restart_sim);

            void addLog(LogSeverity sev, const std::string &msg);
            void scrubTimelineTo(float target_seconds);
            void applyParametricMotionsAt(float t_seconds);

            float timelineTime() const { return timeline_time_; }
            void resetTimeline() { timeline_time_ = 0.0f; }

            std::function<void(const std::string &scene_json_text)> onApplyAiScene;

        private:
            void drawOutputConsole();
            void drawHistoryPanel();
            void drawVfxTimeline(bool &io_playing, std::function<void()> on_restart_sim);
            void drawDebuggerPanel();
            void drawAiCopilotPanel();

            Engine *engine_ = nullptr;
            SelectionManager *selection_ = nullptr;
            UndoRedoManager *undo_redo_ = nullptr;
            std::string asset_root_ = "assets";

            std::deque<EditorLogEntry> logs_;
            std::string log_filter_;
            bool auto_scroll_log_ = true;

            float timeline_time_ = 0.0f;
            float timeline_duration_ = 12.0f;
            bool timeline_loop_ = true;

            std::vector<float> frame_ms_ring_;
            size_t frame_ms_head_ = 0;

            AI::AiSceneGenerator ai_gen_;
            char ai_prompt_buf_[512] = "Create a futuristic courtyard with glowing pillars, warm lights, and floating embers";
            bool ai_refine_current_ = false;
            std::string ai_status_msg_;
        };

    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_UI_BOTTOM_PANELS_HPP__ */
