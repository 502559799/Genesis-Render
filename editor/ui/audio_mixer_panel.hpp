/*
 * Genesis Render Editor - Visual DAW-Style Audio Mixer & Spatial Acoustics Panel (P4-4)
 */
#ifndef __GENESIS_EDITOR_UI_AUDIO_MIXER_PANEL_HPP__
#define __GENESIS_EDITOR_UI_AUDIO_MIXER_PANEL_HPP__

#include "editor/core/selection_manager.hpp"
#include "editor/core/undo_redo_manager.hpp"
#include "engine/engine.hpp"
#include "audio/audio_effect.hpp"

#include <functional>
#include <string>
#include <unordered_map>

namespace Genesis
{
    namespace Editor
    {
        class AudioMixerPanel
        {
        public:
            void initialize(Engine *engine, SelectionManager *selection, UndoRedoManager *undo_redo);
            void setAssetRoot(const std::string &root) { asset_root_ = root; }

            void draw();
            void inspectBus(const std::string &name);
            void drawInspector();
            bool renameInspectedBus(const std::string &new_name);
            bool removeInspectedBus();
            std::function<void(ECS::Entity)> onRevealNode;

            std::function<void(const std::string &msg, int severity)> onLog;

        private:
            void pushLayoutUndo(const std::string &label, const std::string &before_json, const std::string *previous_path = nullptr);
            void drawToolbar(bool compact);
            void drawLayoutPopup();
            void drawNewBus();
            bool confirm(const char *id, Audio::AudioHelpText message);
            const char *localize(Audio::AudioHelpText help) const;
            void tip(Audio::AudioHelpText help) const;
            void drawGuide();
            void restoreDock();
            void drawBusLinks(const std::string &name);
            void drawRoute(int bus_idx, const std::string &output, float width);
            void trackEdit(const std::string &label);
            void drawSnapshotsBar(bool compact);
            void drawChannelStrip(int bus_idx, const Audio::BusMeterSnapshot &meter, float dt, float width);

            void drawSpectrumCanvas(int bus_idx);
            void drawBusManagementSection(int bus_idx);
            void drawDuckingSection(int bus_idx);
            void drawEffectChainSection(int bus_idx);
            void applyDspPresetToBus(int bus_idx, int preset_id);
            void auditionSelectedBus(int bus_idx);

            Engine *engine_ = nullptr;
            SelectionManager *selection_ = nullptr;
            UndoRedoManager *undo_redo_ = nullptr;
            std::string asset_root_ = "assets";

            std::string rename_source_;
            std::string scroll_to_bus_;
            unsigned int expanded_dock_ = 0;
            float previous_height_ = 0.0f;
            bool prefer_chinese_ = true;
            float snapshot_fade_sec_ = 0.40f;
            char new_bus_name_[64] = "Voice";
            char rename_bus_buf_[64] = "";
            char new_snap_name_[64] = "CustomMix";
            char layout_path_buf_[256] = "audio/mix.bus.json";

            std::string edit_before_json_;

            struct PeakHoldState
            {
                float peak_l_db = -80.0f;
                float peak_r_db = -80.0f;
            };
            std::unordered_map<std::string, PeakHoldState> peak_holds_;
        };
    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_UI_AUDIO_MIXER_PANEL_HPP__ */
