/*
 * Genesis Render Editor - Bottom Dock Panels
 */
#ifndef __GENESIS_EDITOR_UI_BOTTOM_PANELS_HPP__
#define __GENESIS_EDITOR_UI_BOTTOM_PANELS_HPP__

#include "ai/ai_scene_generator.hpp"
#include "ai/external_3d_provider.hpp"
#include "assets/memory_budget.hpp"
#include "assets/resource_closure.hpp"
#include "editor/core/selection_manager.hpp"
#include "editor/core/undo_redo_manager.hpp"
#include "editor/ui/animation_editor.hpp"
#include "editor/ui/audio_mixer_panel.hpp"
#include "editor/ui/nav_bt_editor.hpp"
#include "engine/engine.hpp"

#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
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

            void setAssetRoot(const std::string &root) { asset_root_ = root; animation_editor_.setAssetRoot(root); nav_bt_editor_.setAssetRoot(root); audio_mixer_.setAssetRoot(root); }
            AudioMixerPanel &audioMixer() { return audio_mixer_; }
            void tick(float dt, bool simulation_playing);
            void draw(bool &io_simulation_playing, std::function<void()> on_restart_sim);

            void addLog(LogSeverity sev, const std::string &msg);
            void scrubTimelineTo(float target_seconds);
            void applyParametricMotionsAt(float t_seconds);

            float timelineTime() const { return timeline_time_; }
            void resetTimeline() { timeline_time_ = 0.0f; has_scene_closure_ = false; has_unused_audit_ = false; }

            std::function<void(const std::string &scene_json_text)> onApplyAiScene;
            std::function<void(const std::string &model_rel_path, const std::string &node_name, bool replace_selected)> onSpawnAiModel;
            std::function<void(int vfx_template_id)> onSpawnVfxTemplate;
            std::function<void(ECS::Entity root)> onSaveAsVfx;
            std::function<void(ECS::Entity entity)> onSaveAnimGraph;
            std::function<void(ECS::Entity entity)> onSaveBehaviorTree;

        private:
            void drawOutputConsole();
            void drawHistoryPanel();
            void drawVfxTimeline(bool &io_playing, std::function<void()> on_restart_sim);
            void drawDebuggerPanel();
            void drawResourcesPanel();
            void drawAiCopilotPanel();
            void startExternal3DAssetJob(const std::string &prompt, bool auto_rig, bool replace_selected);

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
            bool ai_use_external_3d_ = false;
            bool ai_auto_rig_3d_ = false;
            bool ai_replace_selected_ = false;
            bool ai_ext3d_inited_ = false;
            int ai_ext3d_max_credits_ = 100;
            int ai_ext3d_quota_ = -1;
            std::string ai_status_msg_;

            std::thread ext3d_worker_;
            std::atomic<bool> ext3d_busy_{false};
            std::atomic<bool> ext3d_done_{false};
            mutable std::mutex ext3d_mutex_;
            std::string ext3d_progress_;
            AI::External3DResult ext3d_result_;
            std::string ext3d_rel_path_;
            std::string ext3d_node_name_;
            bool ext3d_replace_sel_ = false;

            bool has_scene_closure_ = false;
            Assets::DependencyClosureReport scene_closure_;
            bool has_unused_audit_ = false;
            Assets::UnusedAssetReport unused_audit_;
            std::string last_evict_summary_;
            AnimationEditor animation_editor_;
            NavBtEditor nav_bt_editor_;
            AudioMixerPanel audio_mixer_;
        };

    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_UI_BOTTOM_PANELS_HPP__ */
