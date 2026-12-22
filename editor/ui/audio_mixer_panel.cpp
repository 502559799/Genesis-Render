/*
 * Genesis Render Editor - Visual DAW-Style Audio Mixer & Spatial Acoustics Panel (P4-4)
 */
#include "editor/ui/audio_mixer_panel.hpp"
#include "audio/audio_effect.hpp"
#include "audio/audio_server.hpp"
#include "audio/audio_stream.hpp"
#include "resource/resource_types.hpp"

#include "imgui.h"
#include "imgui_internal.h"
#include "audio/audio_components.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace Genesis
{
    namespace Editor
    {
        namespace
        {
            float dbToMeterNorm(float db)
            {
                return Math::clampf((db + 60.0f) / 60.0f, 0.0f, 1.0f);
            }

            ImU32 meterColorForNorm(float norm)
            {
                if (norm > 0.92f) return IM_COL32(246, 76, 76, 255);   // Red (-5..0 dB)
                if (norm > 0.76f) return IM_COL32(248, 198, 64, 255);  // Amber (-14..-5 dB)
                return IM_COL32(64, 224, 132, 255);                    // Emerald (-60..-14 dB)
            }

            std::string makeRelativeAudioPath(const std::string &path, const std::string &asset_root)
            {
                if (path.empty() || asset_root.empty()) return path;
                std::string root = asset_root;
                if (root.back() != '/' && root.back() != '\\') root.push_back('/');
                if (path.rfind(root, 0) == 0) return path.substr(root.size());
                return path;
            }

            // Visit only on demand (navigation popup or a structural edit).
            template<class Fn>
            void visitAudioLinks(ECS::World &world, Fn link)
            {
                world.each<ECS::AudioStreamPlayerComponent>([&](ECS::Entity e, auto &p) { link(e, p.bus, "Player"); });
                world.each<ECS::AudioStreamPlayer2DComponent>([&](ECS::Entity e, auto &p) { link(e, p.bus, "Player 2D"); });
                world.each<ECS::AudioStreamPlayer3DComponent>([&](ECS::Entity e, auto &p) { link(e, p.bus, "Player 3D"); });
                world.each<ECS::AudioReverbZoneComponent>([&](ECS::Entity e, auto &z) { link(e, z.reverb_bus, "Zone"); });
                world.each<ECS::AudioReactiveComponent>([&](ECS::Entity e, auto &r) { link(e, r.bus, "Reactive"); });
            }
        } // namespace

        void AudioMixerPanel::initialize(Engine *engine, SelectionManager *selection, UndoRedoManager *undo_redo)
        {
            engine_ = engine;
            selection_ = selection;
            undo_redo_ = undo_redo;
            rename_source_.clear();
            scroll_to_bus_.clear();
            peak_holds_.clear();
        }

        void AudioMixerPanel::pushLayoutUndo(const std::string &label, const std::string &before_json, const std::string *previous_path)
        {
            if (!engine_ || !engine_->hasAudio() || !undo_redo_) return;
            const std::string after_json = engine_->audio().saveBusLayoutJson(0);
            const bool change_path = previous_path != nullptr;
            const std::string old_path = change_path ? *previous_path : "";
            const std::string new_path = change_path ? engine_->audio().busLayoutPath() : "";
            if (before_json == after_json && old_path == new_path) return;
            Engine *eng = engine_;
            undo_redo_->push(
                label,
                [eng, before_json, change_path, old_path]() {
                    if (!eng || !eng->hasAudio()) return;
                    eng->audio().loadBusLayoutJson(before_json);
                    if (change_path) eng->audio().setBusLayoutPath(old_path);
                },
                [eng, after_json, change_path, new_path]() {
                    if (!eng || !eng->hasAudio()) return;
                    eng->audio().loadBusLayoutJson(after_json);
                    if (change_path) eng->audio().setBusLayoutPath(new_path);
                });
        }

        void AudioMixerPanel::auditionSelectedBus(int bus_idx)
        {
            if (!engine_ || !engine_->hasAudio()) return;
            Audio::AudioServer &as = engine_->audio();
            const std::string bus_name = as.getBusName(bus_idx);
            if (bus_name.empty()) return;

            // Enable live monitor when user explicitly clicks Audition
            as.setPreviewMonitor(true);

            // Prefer bundled chime if available, otherwise synthesize a crisp chord
            Audio::AudioStreamPtr stream;
            const std::string chime_path = ResourceIO::joinPath(asset_root_, "audio/spatial_chime.mp3");
            if (ResourceIO::fileExists(chime_path))
            {
                stream = as.loadStream(chime_path, true);
            }
            if (!stream)
            {
                auto gen = std::make_shared<Audio::AudioStreamGenerator>(Audio::AudioWaveform::SynthChord, 440.0f, 0.35f, 0.85);
                stream = gen;
            }
            Audio::VoiceParams vp;
            vp.bus = bus_name;
            vp.volume_db = -3.0f;
            vp.spatial_mode = Audio::VoiceSpatialMode::Global;
            as.play(stream, vp);
            if (onLog) onLog("Auditioning bus '" + bus_name + "'", 0);
        }

        void AudioMixerPanel::applyDspPresetToBus(int bus_idx, int preset_id)
        {
            if (!engine_ || !engine_->hasAudio()) return;
            Audio::AudioServer &as = engine_->audio();
            if (bus_idx < 0 || bus_idx >= as.busCount()) return;
            const std::string before = as.saveBusLayoutJson(0);
            const std::string bname = as.getBusName(bus_idx);
            as.clearBusEffects(bus_idx);

            const char *preset_name = "Studio Polish";
            switch (preset_id)
            {
            case 0: // Studio Polish (EQ + StereoEnhance)
            {
                preset_name = "Studio Polish";
                const int eq = as.addBusEffectByType(bus_idx, Audio::AudioEffectType::EQ);
                as.setBusEffectParam(bus_idx, eq, "low_db", 1.8f);
                as.setBusEffectParam(bus_idx, eq, "high_db", 1.4f);
                const int se = as.addBusEffectByType(bus_idx, Audio::AudioEffectType::StereoEnhance);
                as.setBusEffectParam(bus_idx, se, "pan_pullout", 1.22f);
                break;
            }
            case 1: // Underwater LPF (LowPass + Chorus)
            {
                preset_name = "Underwater LPF";
                const int lpf = as.addBusEffectByType(bus_idx, Audio::AudioEffectType::LowPassFilter);
                as.setBusEffectParam(bus_idx, lpf, "cutoff_hz", 480.0f);
                as.setBusEffectParam(bus_idx, lpf, "resonance", 2.1f);
                const int ch = as.addBusEffectByType(bus_idx, Audio::AudioEffectType::Chorus);
                as.setBusEffectParam(bus_idx, ch, "wet", 0.52f);
                break;
            }
            case 2: // Cathedral Hall (Reverb + Dotted-8th Delay)
            {
                preset_name = "Cathedral Hall";
                const int rev = as.addBusEffectByType(bus_idx, Audio::AudioEffectType::Reverb);
                as.setBusEffectParam(bus_idx, rev, "room_size", 0.92f);
                as.setBusEffectParam(bus_idx, rev, "wet", 0.58f);
                as.setBusEffectParam(bus_idx, rev, "dry", 0.72f);
                const int dly = as.addBusEffectByType(bus_idx, Audio::AudioEffectType::Delay);
                as.setBusEffectParam(bus_idx, dly, "delay_ms", 375.0f);
                as.setBusEffectParam(bus_idx, dly, "feedback_db", -7.5f);
                as.setBusEffectParam(bus_idx, dly, "pan", 0.50f);
                as.setBusEffectParam(bus_idx, dly, "wet", 0.32f);
                break;
            }
            case 3: // Lo-Fi Cyber +12st (Bitcrush Distortion + PitchShift)
            {
                preset_name = "Lo-Fi Cyber +12st";
                const int dist = as.addBusEffectByType(bus_idx, Audio::AudioEffectType::Distortion);
                as.setBusEffectParam(bus_idx, dist, "mode", 2.0f);
                as.setBusEffectParam(bus_idx, dist, "drive", 0.50f);
                as.setBusEffectParam(bus_idx, dist, "mix", 0.52f);
                const int ps = as.addBusEffectByType(bus_idx, Audio::AudioEffectType::PitchShift);
                as.setBusEffectParam(bus_idx, ps, "semitones", 12.0f);
                as.setBusEffectParam(bus_idx, ps, "mix", 0.35f);
                break;
            }
            case 4: // Voice Broadcast (HighPass + Compressor + Limiter)
            default:
            {
                preset_name = "Voice Broadcast";
                const int hpf = as.addBusEffectByType(bus_idx, Audio::AudioEffectType::HighPassFilter);
                as.setBusEffectParam(bus_idx, hpf, "cutoff_hz", 110.0f);
                const int cmp = as.addBusEffectByType(bus_idx, Audio::AudioEffectType::Compressor);
                as.setBusEffectParam(bus_idx, cmp, "threshold_db", -16.0f);
                as.setBusEffectParam(bus_idx, cmp, "ratio", 4.0f);
                as.setBusEffectParam(bus_idx, cmp, "gain_db", 2.5f);
                const int lim = as.addBusEffectByType(bus_idx, Audio::AudioEffectType::Limiter);
                as.setBusEffectParam(bus_idx, lim, "ceiling_db", -1.0f);
                break;
            }
            }
            pushLayoutUndo(std::string("Apply DSP Preset '") + preset_name + "' on " + bname, before);
            if (onLog) onLog(std::string("Applied DSP preset '") + preset_name + "' to bus '" + bname + "'", 1);
        }

        const char *AudioMixerPanel::localize(Audio::AudioHelpText help) const
        {
            return prefer_chinese_ && help.zh && ImGui::GetFont()->FindGlyphNoFallback(0x58f0) ? help.zh : help.en;
        }

        void AudioMixerPanel::tip(Audio::AudioHelpText help) const
        {
            if (!ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) || ImGui::IsMouseDown(0)) return;
            // Avoid covering adjacent controls as the pointer passes over a channel.
            const auto *ctx = ImGui::GetCurrentContext();
            if (ctx->HoveredId != 0 && ctx->HoveredIdTimer < 0.30f) return;
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + std::min(350.0f, ImGui::GetIO().DisplaySize.x * 0.8f));
            ImGui::TextUnformatted(localize(help));
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }

        void AudioMixerPanel::trackEdit(const std::string &label)
        {
            if (ImGui::IsItemActivated()) edit_before_json_ = engine_->audio().saveBusLayoutJson(0);
            if (ImGui::IsItemDeactivatedAfterEdit() && !edit_before_json_.empty())
            {
                pushLayoutUndo(label, edit_before_json_);
                edit_before_json_.clear();
            }
        }

        void AudioMixerPanel::inspectBus(const std::string &name)
        {
            if (!selection_ || !engine_ || !engine_->hasAudio()) return;
            const std::string bus = name.empty() ? "Master" : name;
            selection_->inspectAudioBus(bus);
            scroll_to_bus_ = bus;
            rename_source_.clear();
        }

        void AudioMixerPanel::restoreDock()
        {
            if (!expanded_dock_) return;
            if (auto *node = ImGui::DockBuilderGetNode(expanded_dock_))
                node->SizeRef.y = previous_height_;
            expanded_dock_ = 0;
        }

        void AudioMixerPanel::draw()
        {
            const bool visible = ImGui::Begin("Audio Mixer");
            if (expanded_dock_ && (!visible || ImGui::GetWindowDockID() != expanded_dock_))
                restoreDock();
            if (!visible || !engine_ || !engine_->hasAudio())
            {
                if (visible) ImGui::TextDisabled("AudioServer is disabled or not initialized.");
                ImGui::End();
                return;
            }

            const auto area = ImGui::GetContentRegionAvail();
            const bool compact = area.y < 180.0f || area.x < 610.0f;
            drawToolbar(compact);
            if (!compact) drawSnapshotsBar(false);
            ImGui::Separator();

            const auto meters = engine_->audio().getAllBusMeters();
            const float width = std::clamp(std::floor((area.x + 4.0f) / std::max<size_t>(1, meters.size())) - 5.0f, 84.0f, 122.0f);
            const float dt = std::clamp(ImGui::GetIO().DeltaTime, 0.001f, 0.1f);
            ImGui::BeginChild("##mixer_strips", ImVec2(0, 0), false, ImGuiWindowFlags_HorizontalScrollbar);
            for (int i = 0; i < static_cast<int>(meters.size()); ++i)
            {
                if (i > 0) ImGui::SameLine(0.0f, 5.0f);
                drawChannelStrip(i, meters[i], dt, width);
                if (meters[i].name == scroll_to_bus_)
                {
                    ImGui::SetScrollHereX(0.5f);
                    scroll_to_bus_.clear();
                }
            }
            ImGui::EndChild();
            ImGui::End();
        }

        void AudioMixerPanel::drawToolbar(bool compact)
        {
            auto &as = engine_->audio();
            const float width = ImGui::GetContentRegionAvail().x;
            const bool narrow = width < 550.0f;
            const auto bus = selection_->inspectedAudioBus();
            const int idx = bus.empty() ? -1 : as.getBusIndex(bus);
            auto *dock = ImGui::GetWindowDockNode();
            const bool can_expand = dock && dock->ParentNode && dock->ParentNode->SplitAxis == ImGuiAxis_Y &&
                                    dock->ParentNode->ChildNodes[1] == dock;
            ImGui::BeginDisabled(!can_expand);
            if (ImGui::SmallButton(expanded_dock_ ? "Restore" : "Expand"))
            {
                if (expanded_dock_) restoreDock();
                else
                {
                    expanded_dock_ = dock->ID;
                    previous_height_ = dock->SizeRef.y;
                    dock->SizeRef.y = std::max(dock->Size.y, std::floor(dock->ParentNode->Size.y * 0.73f));
                }
            }
            ImGui::EndDisabled();
            tip({"Enlarge the bottom dock. Restore or switch tabs to return. Floating windows can be resized by hand.",
                 "放大底部面板。点 Restore 或切换标签可恢复原高度。浮动窗口可直接拖动调整。"});
            ImGui::SameLine();
            if (ImGui::SmallButton("?")) ImGui::OpenPopup("Mixer guide");
            tip({"Quick start, signal flow and help language.", "打开快速入门，查看声音走向和切换说明语言。"});
            drawGuide();

            ImGui::SameLine();
            const bool monitor = as.previewMonitor();
            if (monitor) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.56f, 0.36f, 1.0f));
            if (ImGui::SmallButton(monitor ? "Monitor ON" : "Monitor OFF")) as.setPreviewMonitor(!monitor);
            if (monitor) ImGui::PopStyleColor();
            tip({"Hear scene audio while editing in 3D. With monitoring off, meters can still move.",
                 "在 3D 编辑时听到场景声音。关闭监听后，电平表仍可变化。"});
            ImGui::SameLine();
            ImGui::BeginDisabled(idx < 0);
            if (ImGui::SmallButton(narrow ? "Test" : "Audition Bus")) auditionSelectedBus(idx);
            ImGui::EndDisabled();
            tip({"Select a bus name first. Play a test sound through its effects and routing. This leaves monitoring on.",
                 "先点通道名称，再通过该通道播放测试音，检查音效和输出。操作后监听会保持开启。"});
            if (width >= 410.0f) ImGui::SameLine();
            if (ImGui::SmallButton("Layout")) ImGui::OpenPopup("##layout");
            tip({"Create a bus, load or save a .bus.json file, change global speed or reset the layout.",
                 "新建总线、读写 .bus.json 文件、修改全局播放速度或重置布局。"});
            drawLayoutPopup();
            if (compact)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Snapshots")) ImGui::OpenPopup("##snapshots");
                tip({"Save and recall a mix with a smooth fade.", "保存和切换混音快照，设置过渡时间。"});
                if (ImGui::BeginPopup("##snapshots"))
                {
                    drawSnapshotsBar(true);
                    ImGui::EndPopup();
                }
            }
            if (!narrow)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("+ Bus")) ImGui::OpenPopup("##new_bus");
                tip({"Group sounds such as dialogue on a new channel. Choose it in a player's Output Bus.",
                     "新建总线，统一调节一组声音，例如所有对白。随后在播放器的 Output Bus 中选择它。"});
                if (ImGui::BeginPopup("##new_bus"))
                {
                    drawNewBus();
                    ImGui::EndPopup();
                }
            }
            const float remaining = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x - ImGui::GetItemRectMax().x;
            if (remaining > 130.0f)
            {
                ImGui::SameLine();
                if (idx >= 0) ImGui::TextDisabled("Bus  %s", bus.c_str());
                else ImGui::TextDisabled("Select a bus name");
                tip({"Click a channel name below to edit its effects in Inspector.", "点击下方总线名称，在右侧 Inspector 编辑效果。"});
            }
        }

        void AudioMixerPanel::drawNewBus()
        {
            ImGui::SetNextItemWidth(135.0f);
            ImGui::InputText("##new_name", new_bus_name_, sizeof(new_bus_name_));
            tip({"Name this group of sounds, for example Voice.", "为这组声音命名，例如 Voice。"});
            ImGui::SameLine();
            if (ImGui::SmallButton("Create Bus") && new_bus_name_[0])
            {
                auto &as = engine_->audio();
                const auto before = as.saveBusLayoutJson(0);
                const int idx = as.addBus(new_bus_name_);
                if (idx >= 0)
                {
                    inspectBus(as.getBusName(idx));
                    pushLayoutUndo("Add Audio Bus " + as.getBusName(idx), before);
                }
                ImGui::CloseCurrentPopup();
            }
            tip({"Create a channel routed to Master. Assign players in Inspector.", "建立通往 Master 的新总线。到播放器中指定输出总线。"});
        }

        void AudioMixerPanel::drawLayoutPopup()
        {
            auto &as = engine_->audio();
            if (!ImGui::BeginPopup("##layout")) return;
            const auto path = as.busLayoutPath();
            if (ImGui::IsWindowAppearing())
            {
                const auto rel = makeRelativeAudioPath(path, asset_root_);
                std::snprintf(layout_path_buf_, sizeof(layout_path_buf_), "%s", rel.empty() ? "audio/mix.bus.json" : rel.c_str());
            }
            ImGui::TextDisabled("New channel");
            drawNewBus();
            ImGui::Separator();
            ImGui::TextDisabled("Bus layout  /  .bus.json");
            ImGui::SetNextItemWidth(std::min(355.0f, ImGui::GetIO().DisplaySize.x * 0.78f));
            ImGui::InputText("##layout_path", layout_path_buf_, sizeof(layout_path_buf_));
            tip({"Use a project-relative file such as audio/mix.bus.json. Save the layout first, then save the scene reference.",
                 "可填写相对资源目录的路径，如 audio/mix.bus.json。先保存混音文件，再保存引用它的场景。"});
            const fs::path dst = fs::path(asset_root_) / layout_path_buf_;
            const bool json = dst.extension() == ".json";
            const bool bus_file = json && dst.stem().extension() == ".bus";
            // Older projects can load a plain .json layout, then save a .bus.json asset.
            ImGui::BeginDisabled(!json);
            const bool load = ImGui::SmallButton("Load");
            tip({"Replace the current buses, effects and snapshots from this file.", "用这个文件替换当前总线、效果和快照。"});
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(!bus_file);
            const bool save = ImGui::SmallButton("Save");
            tip({"Write buses, routing, effects, ducking and snapshots to disk.", "将总线、输出、效果、自动压低音量设置和快照写入文件。"});
            ImGui::EndDisabled();
            ImGui::SameLine();
            const bool reset = ImGui::SmallButton("Reset");
            tip({"Reset all buses to engine defaults and remove snapshots from the current mix. Files stay on disk.",
                 "恢复引擎默认总线，清空当前混音快照。磁盘上的文件会保留。"});
            if (!bus_file) ImGui::TextDisabled("Save as a .bus.json file.");
            std::error_code ec;
            if (load) ImGui::OpenPopup("Replace current mix?");
            if (reset) ImGui::OpenPopup("Reset buses and snapshots?");
            bool write = false;
            if (save)
            {
                if (fs::exists(dst, ec)) ImGui::OpenPopup("Overwrite layout file?");
                else write = true;
            }
            const bool replace = confirm("Replace current mix?", {"Loading discards unsaved mix changes.", "加载会替换未保存的混音改动。"});
            const bool defaults = confirm("Reset buses and snapshots?", {"Discard the current mix and snapshots?", "恢复默认总线并清空当前混音快照？"});
            write |= confirm("Overwrite layout file?", {"Replace this file on disk? Undo cannot restore the file.", "将覆盖磁盘文件，撤销操作无法恢复该文件。"});
            if (replace || defaults || write)
            {
                const auto before = as.saveBusLayoutJson(0);
                std::string error;
                bool ok = true;
                if (defaults) as.resetDefaultBusLayout();
                else if (replace) ok = as.loadBusLayoutFile(dst.string(), &error);
                else
                {
                    fs::create_directories(dst.parent_path(), ec);
                    ok = as.saveBusLayoutFile(dst.string(), &error);
                    if (ok) as.setBusLayoutPath(dst.string());
                }
                if (ok)
                {
                    if (!write)
                    {
                        pushLayoutUndo(defaults ? "Reset Audio Bus Layout" : "Load Audio Bus Layout", before, &path);
                        inspectBus("Master");
                        peak_holds_.clear();
                    }
                    if (onLog) onLog(defaults ? "Restored default bus layout" : (write ? "Saved " : "Loaded ") + dst.string(), 1);
                    ImGui::CloseCurrentPopup();
                }
                else if (onLog) onLog("Bus layout error: " + error, 3);
            }
            ImGui::Separator();
            float speed = as.playbackSpeedScale();
            ImGui::SetNextItemWidth(80.0f);
            if (ImGui::DragFloat("Speed", &speed, 0.02f, 0.25f, 2.0f, "%.2fx")) as.setPlaybackSpeedScale(speed);
            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) as.setPlaybackSpeedScale(1.0f);
            tip({"Changes global audio playback speed. Double-click to restore 1x.", "修改全局音频播放速度。双击恢复正常速度。"});
            ImGui::TextDisabled("%u Hz   |   Voices %u", as.sampleRate(), as.activeVoiceCount());
            tip({"Output sample rate and number of active voices.", "输出采样率和当前活动的声音数量。"});
            ImGui::EndPopup();
        }

        bool AudioMixerPanel::confirm(const char *id, Audio::AudioHelpText message)
        {
            if (!ImGui::BeginPopup(id)) return false;
            ImGui::TextUnformatted(id);
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 295.0f);
            ImGui::TextUnformatted(localize(message));
            ImGui::PopTextWrapPos();
            ImGui::Separator();
            const bool accept = ImGui::Button("Confirm");
            ImGui::SameLine();
            if (ImGui::Button("Cancel") || accept) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            return accept;
        }

        void AudioMixerPanel::drawSnapshotsBar(bool compact)
        {
            auto &as = engine_->audio();
            const auto names = as.snapshotNames();
            const auto active = as.activeSnapshotName();
            ImGui::TextDisabled("Snapshots");
            tip({"Recall volume, mute, bypass and matching effects. Right-click a name to manage it. Save the layout to keep changes.",
                 "切换音量、静音、效果开关和已有的效果参数。右键名称可管理快照。保存布局后才能写入磁盘。"});
            float needed = 260.0f;
            for (const auto &sn : names)
                needed += ImGui::CalcTextSize(sn.c_str()).x + 2 * ImGui::GetStyle().FramePadding.x + ImGui::GetStyle().ItemSpacing.x;
            const bool dropdown = !compact && needed > ImGui::GetWindowWidth();
            if (dropdown)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Choose...")) ImGui::OpenPopup("##all_snaps");
                tip({"Open all mix snapshots.", "查看全部混音快照。"});
            }
            if (!dropdown || ImGui::BeginPopup("##all_snaps"))
            {
                for (const auto &sn : names)
                {
                    if (!compact && !dropdown) ImGui::SameLine();
                    ImGui::PushID(sn.c_str());
                    const bool selected = sn == active;
                    if (selected) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.52f, 0.72f, 1.0f));
                    if (ImGui::SmallButton(sn.c_str()))
                    {
                        const auto before = as.saveBusLayoutJson(0);
                        as.applySnapshot(sn, snapshot_fade_sec_);
                        pushLayoutUndo("Apply Mix Snapshot " + sn, before);
                    }
                    if (selected) ImGui::PopStyleColor();
                    tip({"Click to fade to this mix. Right-click to update or delete it.", "点击平滑切换到这套混音。右键可更新或删除。"});
                    if (ImGui::BeginPopupContextItem("##snapshot_menu"))
                    {
                        if (ImGui::Button("Overwrite With Current Mix")) ImGui::OpenPopup("Overwrite snapshot?");
                        tip({"Replace this snapshot with the current mix.", "使用当前混音覆盖此快照。"});
                        if (ImGui::Button("Delete Snapshot")) ImGui::OpenPopup("Delete snapshot?");
                        tip({"Remove only this saved mix from the layout.", "仅从布局中删除这份快照。"});
                        const bool overwrite = confirm("Overwrite snapshot?", {"Replace its saved mix settings?", "覆盖这一份混音设置？"});
                        if (overwrite || confirm("Delete snapshot?", {"Remove this snapshot?", "删除这份快照？"}))
                        {
                            const auto before = as.saveBusLayoutJson(0);
                            if (overwrite) as.saveSnapshot(sn);
                            else as.removeSnapshot(sn);
                            pushLayoutUndo((overwrite ? "Overwrite Snapshot " : "Delete Snapshot ") + sn, before);
                            ImGui::CloseCurrentPopup();
                        }
                        ImGui::EndPopup();
                    }
                    ImGui::PopID();
                }
                if (dropdown) ImGui::EndPopup();
            }
            if (!compact) ImGui::SameLine();
            if (ImGui::SmallButton("+ Save Snap")) ImGui::OpenPopup("##save_snap");
            tip({"Capture this mix in memory. Save the layout to keep snapshots on disk.", "记录当前混音。还需要保存布局，才能把快照写入文件。"});
            if (ImGui::BeginPopup("##save_snap"))
            {
                ImGui::SetNextItemWidth(160.0f);
                ImGui::InputText("Name", new_snap_name_, sizeof(new_snap_name_));
                tip({"Use a unique name, for example Pause.", "输入新名称，例如 Pause。"});
                const bool duplicate = as.hasSnapshot(new_snap_name_);
                if (duplicate) ImGui::TextDisabled("Name in use. Right-click the snapshot to update.");
                ImGui::BeginDisabled(duplicate || !new_snap_name_[0]);
                if (ImGui::Button("Save"))
                {
                    const auto before = as.saveBusLayoutJson(0);
                    as.saveSnapshot(new_snap_name_);
                    pushLayoutUndo(std::string("Save Mix Snapshot ") + new_snap_name_, before);
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndDisabled();
                tip({"Save current settings as a new snapshot in memory.", "在内存中创建当前混音的快照。"});
                ImGui::EndPopup();
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(58.0f);
            ImGui::DragFloat("Fade (s)", &snapshot_fade_sec_, 0.05f, 0.0f, 5.0f, "%.2f");
            tip({"Seconds to blend into the next mix. Zero switches immediately.", "切换到下一套混音的时间，单位为秒。0 表示立即生效。"});
            if (as.isSnapshotTransitioning())
            {
                ImGui::SameLine();
                ImGui::TextDisabled("%.0f%%", as.snapshotTransitionProgress() * 100);
                tip({"Progress toward the target mix.", "当前混音的过渡进度。"});
            }
        }

        void AudioMixerPanel::drawRoute(int bus_idx, const std::string &output, float width)
        {
            auto &as = engine_->audio();
            if (bus_idx == 0)
            {
                ImGui::TextDisabled("-> Speakers");
                tip({"Master is the final mix sent to the audio device.", "Master 汇总所有通道，送到声音输出设备。"});
                return;
            }
            const auto dest = output.empty() ? std::string("Master") : output;
            ImGui::SetNextItemWidth(width);
            const bool open = ImGui::BeginCombo("##send", ("-> " + dest).c_str(), ImGuiComboFlags_NoArrowButton);
            if (!open) tip({"Choose where this channel goes next. A cycle would send sound back to itself.",
                            "选择该通道的下一级输出。标记 cycle 的选项会让声音绕回自己，不能选择。"});
            if (!open) return;
            for (int i = 0; i < as.busCount(); ++i)
            {
                if (i == bus_idx) continue;
                const auto name = as.getBusName(i);
                const bool ok = as.canBusSendTo(bus_idx, name);
                ImGui::BeginDisabled(!ok);
                if (ImGui::Selectable((ok ? name : name + " (cycle)").c_str(), name == dest))
                {
                    const auto before = as.saveBusLayoutJson(0);
                    as.setBusSend(bus_idx, name);
                    pushLayoutUndo("Route " + as.getBusName(bus_idx) + " -> " + name, before);
                }
                ImGui::EndDisabled();
                if (!ok) tip({"Blocked to prevent a feedback loop.", "不能送回上一级通道，会形成循环。"});
            }
            ImGui::EndCombo();
        }

        void AudioMixerPanel::drawChannelStrip(int bus_idx, const Audio::BusMeterSnapshot &meter, float dt, float width)
        {
            auto &as = engine_->audio();
            const bool selected = meter.name == selection_->inspectedAudioBus();
            ImGui::PushID(bus_idx);
            ImGui::PushStyleColor(ImGuiCol_Border, selected ? ImVec4(0.24f, 0.80f, 0.98f, 1.0f)
                                                            : ImVec4(0.24f, 0.27f, 0.34f, 0.80f));
            ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, selected ? 2.0f : 1.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(5.0f, 4.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 3.0f));
            const float strip_h = std::max(70.0f, ImGui::GetContentRegionAvail().y - 1.0f);
            ImGui::BeginChild("##strip", ImVec2(width, strip_h), true, ImGuiWindowFlags_NoScrollbar);
            const float inner = ImGui::GetContentRegionAvail().x;
            if (bus_idx == 0) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.86f, 0.36f, 1.0f));
            if (ImGui::Selectable(meter.name.c_str(), selected, 0, ImVec2(inner, ImGui::GetTextLineHeight())))
            {
                inspectBus(meter.name);
                ImGui::SetWindowFocus("Inspector");
            }
            if (bus_idx == 0) ImGui::PopStyleColor();
            tip({"Select this bus to see its connected nodes, spectrum, effects and ducking in Inspector.",
                 "点击总线名称，在右侧查看相连节点、频谱、效果和自动压低音量设置。"});
            if (strip_h >= 133.0f) drawRoute(bus_idx, meter.send, inner);
            const bool show_readout = strip_h >= 98.0f;
            const float readout = show_readout ? ImGui::GetTextLineHeightWithSpacing() : 0;
            const float fader_h = std::max(17.0f, ImGui::GetContentRegionAvail().y - readout - 26.0f);
            float vol_db = meter.volume_db;
            const bool moved = ImGui::VSliderFloat("##vol", ImVec2(inner * 0.32f, fader_h), &vol_db, -60.0f, 12.0f, "");
            trackEdit("Adjust Volume " + meter.name);
            if (moved) as.setBusVolumeDb(bus_idx, vol_db);
            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0))
            {
                const auto before = as.saveBusLayoutJson(0);
                as.setBusVolumeDb(bus_idx, 0.0f);
                pushLayoutUndo("Reset Volume " + meter.name, before);
            }
            tip({"Drag to change the whole group's volume. Double-click for 0 dB, the original level.",
                 "上下拖动调节整组声音。双击回到 0 dB，保持原音量。"});
            // Peak-hold decay
            PeakHoldState &ph = peak_holds_[meter.name];
            ph.peak_l_db = std::max(meter.peak_left_db, ph.peak_l_db - 22.0f * dt);
            ph.peak_r_db = std::max(meter.peak_right_db, ph.peak_r_db - 22.0f * dt);

            ImGui::SameLine(0.0f, 8.0f);
            const ImVec2 mpos = ImGui::GetCursorScreenPos();
            const float bar_w = (inner * 0.68f - 21.0f) * 0.5f;
            const float gap = 3.0f;
            const float gr_w = 6.0f;
            const float total_w = bar_w * 2.0f + gap + 4.0f + gr_w;
            ImGui::Dummy(ImVec2(total_w, fader_h));
            ImDrawList *dl = ImGui::GetWindowDrawList();

            auto drawBar = [&](float x0, float peak_db, float hold_db) {
                const ImVec2 bg0(x0, mpos.y);
                const ImVec2 bg1(x0 + bar_w, mpos.y + fader_h);
                dl->AddRectFilled(bg0, bg1, IM_COL32(18, 22, 28, 255), 2.0f);
                const float norm = dbToMeterNorm(peak_db);
                const int segs = std::clamp(int(fader_h / 4), 5, 32);
                const float seg_h = fader_h / static_cast<float>(segs);
                for (int s = 0; s < segs; ++s)
                {
                    const float sn = static_cast<float>(s + 1) / static_cast<float>(segs);
                    if (sn > norm + 0.01f) break;
                    const float sy1 = mpos.y + fader_h - static_cast<float>(s) * seg_h - 1.0f;
                    const float sy0 = sy1 - seg_h + 2.0f;
                    dl->AddRectFilled(ImVec2(x0 + 1.0f, sy0), ImVec2(x0 + bar_w - 1.0f, sy1), meterColorForNorm(sn));
                }
                const float hold_n = dbToMeterNorm(hold_db);
                if (hold_n > 0.02f)
                {
                    const float hy = mpos.y + fader_h * (1.0f - hold_n);
                    dl->AddLine(ImVec2(x0 + 1.0f, hy), ImVec2(x0 + bar_w - 1.0f, hy), IM_COL32(250, 252, 255, 230), 1.5f);
                }
                dl->AddRect(bg0, bg1, IM_COL32(52, 58, 70, 220), 2.0f);
            };
            drawBar(mpos.x, meter.peak_left_db, ph.peak_l_db);
            drawBar(mpos.x + bar_w + gap, meter.peak_right_db, ph.peak_r_db);

            // Ducking Gain Reduction (GR) top-down amber meter
            const float gr_x = mpos.x + bar_w * 2.0f + gap + 4.0f;
            dl->AddRectFilled(ImVec2(gr_x, mpos.y), ImVec2(gr_x + gr_w, mpos.y + fader_h), IM_COL32(22, 22, 28, 255), 2.0f);
            if (meter.duck_gain_db < -0.05f)
            {
                const float gr_n = Math::clampf(-meter.duck_gain_db / 24.0f, 0.0f, 1.0f);
                dl->AddRectFilled(ImVec2(gr_x + 1.0f, mpos.y + 1.0f),
                                  ImVec2(gr_x + gr_w - 1.0f, mpos.y + 1.0f + (fader_h - 2.0f) * gr_n),
                                  IM_COL32(255, 148, 42, 255));
            }

            tip({"Left and right peaks rise from green to red near 0 dB. White lines hold recent peaks. Orange drops show ducking.",
                 "左右声道电平从绿色升到接近 0 dB 的红色。白线保留近期峰值，向下的橙色条表示自动压低的音量。"});
            if (show_readout)
            {
                if (meter.duck_gain_db <= -0.5f && inner >= 90)
                    ImGui::TextColored(ImVec4(1, 0.68f, 0.28f, 1), "%+.1f (%.0f)", vol_db, meter.duck_gain_db);
                else
                    ImGui::Text("%+.1f dB", vol_db);
                tip({"Fader setting in dB. Parentheses show additional automatic gain reduction.",
                     "推子设定的音量。括号中是额外自动压低的音量，单位为 dB。"});
            }
            // Mute / Solo / Bypass compact buttons
            auto msbButton = [&](const char *lbl, bool active, ImVec4 col, Audio::AudioHelpText help) -> bool {
                if (active) ImGui::PushStyleColor(ImGuiCol_Button, col);
                const bool clicked = ImGui::Button(lbl, ImVec2(std::floor((inner - 8.0f) / 3), 18.0f));
                if (active) ImGui::PopStyleColor();
                tip(help);
                return clicked;
            };
            if (msbButton("M", meter.mute, ImVec4(0.80f, 0.20f, 0.22f, 1.0f), {"Mute this group without changing the fader. Click again to listen.", "静音这一组声音，保留推子位置。再点一次恢复。"}))
            {
                const std::string before = as.saveBusLayoutJson(0);
                as.setBusMute(bus_idx, !meter.mute);
                pushLayoutUndo("Toggle Mute " + meter.name, before);
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (msbButton("S", meter.solo, ImVec4(0.82f, 0.64f, 0.14f, 1.0f), {"Solo this bus to isolate it. Click again to clear solo.", "单独听此总线，方便检查某组声音。再点一次取消。"}))
            {
                const std::string before = as.saveBusLayoutJson(0);
                as.setBusSolo(bus_idx, !meter.solo);
                pushLayoutUndo("Toggle Solo " + meter.name, before);
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (msbButton("B", meter.bypass_effects, ImVec4(0.24f, 0.52f, 0.84f, 1.0f), {"Bypass all effects on this bus to compare with the original. Settings are preserved.", "跳过该总线的全部效果，方便和原声对比。参数会保留。"}))
            {
                const std::string before = as.saveBusLayoutJson(0);
                as.setBusBypassEffects(bus_idx, !meter.bypass_effects);
                pushLayoutUndo("Toggle Bypass FX " + meter.name, before);
            }

            ImGui::EndChild();
            ImGui::PopStyleVar(3);
            ImGui::PopStyleColor();
            ImGui::PopID();
        }

        void AudioMixerPanel::drawBusLinks(const std::string &name)
        {
            if (ImGui::SmallButton(ImGui::GetContentRegionAvail().x < 163 ? "Nodes" : "Linked nodes")) ImGui::OpenPopup("##links");
            tip({"Jump to a player, reverb zone or reactive node that uses this bus.", "定位使用此总线的播放器、混响区或跟随声音变化的节点。"});
            if (!ImGui::BeginPopup("##links")) return;
            auto &world = engine_->world();
            int links = 0;
            auto link = [&](ECS::Entity e, const std::string &target, const char *role) {
                if (target != name || !isAuthoredNode(world, e)) return;
                ImGui::PushID(links++);
                if (ImGui::Selectable((world.entityName(e) + "  /  " + role).c_str()) && onRevealNode)
                    onRevealNode(e);
                ImGui::PopID();
            };
            visitAudioLinks(world, link);
            if (!links) ImGui::TextDisabled("No direct scene links.");
            ImGui::EndPopup();
        }

        void AudioMixerPanel::drawInspector()
        {
            auto &as = engine_->audio();
            const auto name = selection_->inspectedAudioBus();
            const int idx = as.getBusIndex(name);
            ImGui::PushID("AudioBus");
            if (rename_source_ != name)
            {
                ImGui::SetScrollY(0);
                rename_source_ = name;
                std::snprintf(rename_bus_buf_, sizeof(rename_bus_buf_), "%s", name.c_str());
            }
            ImGui::TextColored(ImVec4(0.35f, 0.88f, 1.0f, 1.0f), "Audio Bus");
            ImGui::SameLine();
            drawBusLinks(name);
            ImGui::SameLine();
            if (ImGui::SmallButton("Mixer"))
            {
                scroll_to_bus_ = name;
                ImGui::SetWindowFocus("Audio Mixer");
            }
            tip({"Show the bottom mixer.", "显示底部混音台。"});
            ImGui::TextWrapped("%s", name.c_str());
            if (idx < 0)
            {
                ImGui::TextWrapped("%s", localize({"This bus is missing from the current layout. Choose an existing output on the linked node.",
                                                     "当前布局没有这个总线。请从关联节点中重新选择输出。"}));
                ImGui::PopID();
                return;
            }
            const auto meter = as.getBusMeter(idx);
            const float w = ImGui::GetContentRegionAvail().x;
            float vol = meter.volume_db;
            ImGui::SetNextItemWidth(std::max(60.0f, w - 70.0f));
            const bool changed = ImGui::SliderFloat("Volume", &vol, -60, 12, "%+.1f dB");
            trackEdit("Adjust Volume " + name);
            if (changed) as.setBusVolumeDb(idx, vol);
            tip({"Level of all sounds on this bus. Zero dB means no gain change.", "整组声音的音量。0 dB 表示不改变原音量。"});
            ImGui::TextDisabled("Output");
            ImGui::SameLine();
            drawRoute(idx, meter.send, std::max(60.0f, w - 70.0f));
            ImGui::TextDisabled("L %+.1f dB   R %+.1f dB", meter.peak_left_db, meter.peak_right_db);
            tip({"Left and right output peaks. Leave room below 0 dB on Master.", "左右声道的输出峰值。建议在 Master 的 0 dB 以下留出余量。"});
            drawSpectrumCanvas(idx);
            tip({"Low to high frequencies run left to right. Taller bars mean more energy. White marks hold peaks. The dot pulses on beats.",
                 "从左到右为低音到高音，柱子越高声音越强。白线记录近期峰值，圆点随节拍变化。"});
            ImGui::Separator();
            if (w < 230.0f) ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2, 3));
            if (ImGui::BeginTabBar("##bus_inspector"))
            {
                const auto label = w < 230 ? "Effects###fx" : "Effects (" + std::to_string(as.getBusEffectCount(idx)) + ")###fx";
                const bool fx_open = ImGui::BeginTabItem(label.c_str());
                tip({"Process sounds on the whole bus, in order.", "依次处理整条总线的声音。"});
                if (fx_open)
                {
                    drawEffectChainSection(idx);
                    ImGui::EndTabItem();
                }
                const bool duck_open = ImGui::BeginTabItem(as.getBusDucking(idx).source_bus.empty() ? "Ducking###duck" : "Ducking *###duck");
                tip({"Lower this group automatically when another bus is loud. An asterisk marks an active trigger.",
                     "其他总线声音变大时自动压低这组声音。星号表示已设置触发总线。"});
                if (duck_open)
                {
                    drawDuckingSection(idx);
                    ImGui::EndTabItem();
                }
                const bool manage_open = ImGui::BeginTabItem("Manage");
                tip({"Rename, move or remove a bus.", "修改名称、移动或删除总线。"});
                if (manage_open)
                {
                    drawBusManagementSection(idx);
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }
            if (w < 230.0f) ImGui::PopStyleVar();
            ImGui::PopID();
        }

        void AudioMixerPanel::drawBusManagementSection(int bus_idx)
        {
            auto &as = engine_->audio();
            if (bus_idx == 0)
            {
                ImGui::TextWrapped("%s", localize({"Master is the permanent output. Select a different bus to rename, move or delete it.",
                                                     "Master 是固定的最终输出。其他总线可以改名、移动或删除。"}));
                return;
            }
            ImGui::SetNextItemWidth(std::max(64.0f, ImGui::GetContentRegionAvail().x - 80.0f));
            ImGui::InputText("##rename", rename_bus_buf_, sizeof(rename_bus_buf_));
            tip({"New name for this bus.", "输入新的总线名称。"});
            ImGui::SameLine();
            if (ImGui::SmallButton("Rename")) renameInspectedBus(rename_bus_buf_);
            tip({"Rename this bus and update linked audio components.", "修改总线名称，并更新相关声音组件的引用。"});
            for (int dir : {-1, 1})
            {
                const int dest = bus_idx + dir;
                ImGui::BeginDisabled(dest <= 0 || dest >= as.busCount());
                if (ImGui::SmallButton(dir < 0 ? "Left" : "Right"))
                {
                    const auto before = as.saveBusLayoutJson(0);
                    if (as.moveBus(bus_idx, dest))
                    {
                        inspectBus(as.getBusName(dest));
                        pushLayoutUndo("Move Audio Bus", before);
                    }
                }
                ImGui::EndDisabled();
                tip({"Change the channel order without changing routing.", "调整显示顺序，保持输出关系不变。"});
                ImGui::SameLine();
            }
            if (ImGui::SmallButton("Delete")) ImGui::OpenPopup("Delete bus?");
            tip({"Delete this bus and route its sources to its output.", "删除该总线，声音会改送到它的下一级输出。"});
            if (confirm("Delete bus?", {"Remove this channel and its effects? Its sources will move to the output bus.",
                                         "删除当前总线和效果？原声音将改送到下一级输出总线。"}))
                removeInspectedBus();
        }

        bool AudioMixerPanel::renameInspectedBus(const std::string &new_name)
        {
            auto &as = engine_->audio();
            const auto old = selection_->inspectedAudioBus();
            const int idx = as.getBusIndex(old);
            if (idx <= 0 || old == new_name || !as.renameBus(idx, new_name)) return false;
            const auto actual = as.getBusName(idx);
            inspectBus(actual);
            // Use the server remap operation in both directions, including live voices.
            auto rename = [eng = engine_, sel = selection_](const std::string &from, const std::string &to) {
                auto &audio = eng->audio();
                if (audio.getBusIndex(to) >= 0 || !audio.renameBus(audio.getBusIndex(from), to)) return false;
                if (sel->inspectedAudioBus() == from) sel->inspectAudioBus(to);
                return true;
            };
            if (undo_redo_)
                undo_redo_->pushChecked("Rename Audio Bus " + old,
                    [=] { return rename(actual, old); }, [=] { return rename(old, actual); });
            return true;
        }

        bool AudioMixerPanel::removeInspectedBus()
        {
            auto &as = engine_->audio();
            const auto name = selection_->inspectedAudioBus();
            const int idx = as.getBusIndex(name);
            if (idx <= 0) return false;
            const auto parent = as.getBusSend(idx);
            const auto before = as.saveBusLayoutJson(0);
            // A parent bus also has its own sources. Only restore links that were
            // moved by this deletion, even if one node has multiple audio roles.
            using Link = std::pair<uint64_t, std::string>;
            std::set<Link> affected;
            visitAudioLinks(engine_->world(), [&](ECS::Entity e, const std::string &target, const char *role) {
                const auto uid = uidOf(engine_->world(), e);
                if (uid && target == name) affected.emplace(uid, role);
            });
            auto remove = [eng = engine_, sel = selection_, name, parent] {
                auto &audio = eng->audio();
                if (!audio.removeBus(audio.getBusIndex(name))) return false;
                if (sel->inspectedAudioBus() == name) sel->inspectAudioBus(parent);
                return true;
            };
            if (!remove()) return false;
            if (undo_redo_)
            {
                undo_redo_->pushChecked("Remove Audio Bus " + name,
                    [eng = engine_, sel = selection_, before, affected = std::move(affected), name, parent] {
                        if (!eng->audio().loadBusLayoutJson(before)) return false;
                        visitAudioLinks(eng->world(), [&](ECS::Entity e, std::string &target, const char *role) {
                            if (target == parent && affected.count({uidOf(eng->world(), e), role})) target = name;
                        });
                        if (sel->inspectedAudioBus() == parent) sel->inspectAudioBus(name);
                        return true;
                    }, remove);
            }
            return true;
        }

        void AudioMixerPanel::drawSpectrumCanvas(int bus_idx)
        {
            Audio::AudioServer &as = engine_->audio();
            const Audio::SpectrumSnapshot spec = as.busSpectrum(bus_idx);
            const float w = std::max(160.0f, ImGui::GetContentRegionAvail().x);
            const float h = 44.0f;
            const ImVec2 p0 = ImGui::GetCursorScreenPos();
            const ImVec2 p1(p0.x + w, p0.y + h);
            ImGui::Dummy(ImVec2(w, h));

            ImDrawList *dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(p0, p1, IM_COL32(14, 18, 26, 255), 4.0f);

            const int bars = 24;
            const float pad = 4.0f;
            const float bw = (w - pad * 2.0f) / static_cast<float>(bars);
            for (int i = 0; i < bars; ++i)
            {
                const size_t src = static_cast<size_t>((i * static_cast<int>(Audio::kSpectrumBandCount)) / bars);
                const float v = Math::clampf(spec.bands[src], 0.0f, 1.0f);
                const float pk = Math::clampf(spec.band_peaks[src], 0.0f, 1.0f);
                const float x0 = p0.x + pad + static_cast<float>(i) * bw + 1.0f;
                const float x1 = x0 + std::max(2.0f, bw - 2.0f);
                const float t = static_cast<float>(i) / static_cast<float>(bars - 1);
                const ImU32 col = IM_COL32(
                    static_cast<int>(50.0f + 190.0f * t),
                    static_cast<int>(220.0f - 120.0f * t),
                    static_cast<int>(255.0f - 40.0f * t),
                    235);
                const float bh = (h - 8.0f) * v;
                if (bh > 1.0f)
                    dl->AddRectFilled(ImVec2(x0, p1.y - 4.0f - bh), ImVec2(x1, p1.y - 4.0f), col, 1.5f);
                if (pk > 0.03f)
                {
                    const float py = p1.y - 4.0f - (h - 8.0f) * pk;
                    dl->AddLine(ImVec2(x0, py), ImVec2(x1, py), IM_COL32(255, 245, 210, 210), 1.5f);
                }
            }

            // Beat LED badge in top-right corner
            const float beat = Math::clampf(spec.summary.beat_strength, 0.0f, 1.0f);
            const ImU32 led = IM_COL32(static_cast<int>(90 + 165 * beat), static_cast<int>(110 + 135 * beat),
                                       static_cast<int>(140 + 90 * beat), 255);
            dl->AddCircleFilled(ImVec2(p1.x - 10.0f, p0.y + 10.0f), 4.5f, led);
            dl->AddRect(p0, p1, IM_COL32(46, 56, 72, 220), 4.0f);
        }

        void AudioMixerPanel::drawDuckingSection(int bus_idx)
        {
            auto &as = engine_->audio();
            auto cfg = as.getBusDucking(bus_idx);
            if (cfg.source_bus.empty())
                ImGui::TextWrapped("%s", localize({"Choose a trigger. When it gets loud, this bus turns down automatically.",
                                                     "选择触发总线。当它的声音变大时，自动降低当前总线的音量。"}));
            else
                ImGui::TextWrapped(localize({"When %s exceeds the threshold, %s turns down automatically.",
                                             "当 %s 超过门限时，自动降低 %s 的音量。"}),
                                   cfg.source_bus.c_str(), as.getBusName(bus_idx).c_str());
            ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - 95.0f));
            if (ImGui::BeginCombo("Duck by", cfg.source_bus.empty() ? "None (Off)" : cfg.source_bus.c_str()))
            {
                for (int i = -1; i < as.busCount(); ++i)
                {
                    if (i == bus_idx) continue;
                    const auto name = i < 0 ? std::string() : as.getBusName(i);
                    if (ImGui::Selectable(i < 0 ? "None (Off)" : name.c_str(), cfg.source_bus == name))
                    {
                        const auto before = as.saveBusLayoutJson(0);
                        cfg.source_bus = name;
                        as.setBusDucking(bus_idx, cfg);
                        pushLayoutUndo("Set Ducking Source", before);
                    }
                }
                ImGui::EndCombo();
            }
            else tip({"The trigger channel stays at its own level. None turns ducking off.", "选择触发总线，它本身的音量保持不变。None 关闭此功能。"});
            if (cfg.source_bus.empty()) return;
            ImGui::TextColored(ImVec4(1, 0.72f, 0.30f, 1), "Gain reduction  %+.1f dB", as.getBusMeter(bus_idx).duck_gain_db);
            tip({"Current reduction (GR) on this bus. Zero means no reduction.", "当前总线被自动压低的音量，简称 GR。0 表示没有压低。"});
            auto param = [&](const char *label, float &v, float lo, float hi, Audio::AudioHelpText help) {
                ImGui::SetNextItemWidth(std::max(55.0f, ImGui::GetContentRegionAvail().x - 112.0f));
                const bool changed = ImGui::SliderFloat(label, &v, lo, hi, "%.1f");
                trackEdit(std::string("Ducking ") + label);
                if (changed) as.setBusDucking(bus_idx, cfg);
                tip(help);
            };
            param("Threshold (dB)", cfg.threshold_db, -80, 0, {"A lower trigger level reacts to quieter sounds.", "门限越低，越轻的声音也会触发。"});
            param("Amount (dB)", cfg.amount_db, -60, 0, {"Maximum reduction. More negative gives dialogue more space.", "最多压低多少音量。数值越小，给对白留出的空间越大。"});
            param("Attack (ms)", cfg.attack_ms, 1, 1000, {"Shorter times lower the music sooner.", "触发后压低音量的时间。越短，音乐越快变轻。"});
            param("Release (ms)", cfg.release_ms, 5, 5000, {"Longer times let music return more gently.", "触发结束后恢复音量的时间。越长，音乐恢复越平缓。"});
        }

        void AudioMixerPanel::drawEffectChainSection(int bus_idx)
        {
            auto &as = engine_->audio();
            const int count = as.getBusEffectCount(bus_idx);
            const bool tight = ImGui::GetContentRegionAvail().x < 235;
            if (ImGui::SmallButton(tight ? "+ DSP" : "+ Add DSP")) ImGui::OpenPopup("##effects");
            tip({"Append an effect. The sound passes through enabled effects from top to bottom.", "在末尾添加声音效果。声音从上到下依次经过开启的效果。"});
            if (ImGui::BeginPopup("##effects"))
            {
                for (int i = 0; i < static_cast<int>(Audio::AudioEffectType::Count); ++i)
                {
                    const auto type = static_cast<Audio::AudioEffectType>(i);
                    if (ImGui::MenuItem(Audio::audioEffectDisplayName(type)))
                    {
                        const auto before = as.saveBusLayoutJson(0);
                        as.addBusEffectByType(bus_idx, type);
                        pushLayoutUndo(std::string("Add DSP ") + Audio::audioEffectDisplayName(type), before);
                    }
                    tip(Audio::audioEffectHelp(type));
                }
                ImGui::EndPopup();
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Presets")) ImGui::OpenPopup("##presets");
            tip({"Replace the entire effect chain on this bus with a preset.", "用一组预设替换当前总线的全部效果。"});
            if (ImGui::BeginPopup("##presets"))
            {
                static const char *names[] = {"Studio Polish", "Underwater LPF", "Cathedral Hall", "Lo-Fi Cyber +12st", "Voice Broadcast"};
                static const Audio::AudioHelpText help[] = {
                    {"EQ and stereo widening add brightness and space.", "用均衡和立体声扩展增加亮度与空间感。"},
                    {"Low-pass and chorus for a muffled underwater sound.", "用低通和合唱模拟水下的声音。"},
                    {"Reverb and delay for a long hall echo.", "混响加延时，模拟大厅的长回声。"},
                    {"Reduce bit depth and mix in a voice one octave up.", "降低位数，混入高八度的声音，产生电子感。"},
                    {"Cut rumble, even out speech and limit peaks.", "去掉低频杂音，平衡人声音量，限制峰值。"}
                };
                for (int i = 0; i < IM_ARRAYSIZE(names); ++i)
                {
                    ImGui::PushID(i);
                    const bool chosen = ImGui::Selectable(names[i], false, ImGuiSelectableFlags_DontClosePopups);
                    tip(help[i]);
                    if (chosen && count) ImGui::OpenPopup("Replace all effects?");
                    if ((chosen && !count) || confirm("Replace all effects?", {"Existing effects and their settings will be replaced.",
                                                                                 "此总线的原有效果和参数将全部被替换。"}))
                    {
                        applyDspPresetToBus(bus_idx, i);
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::PopID();
                }
                ImGui::EndPopup();
            }
            if (count == 0)
            {
                ImGui::TextWrapped("%s", localize({"No effects yet. Add a DSP effect or pick a preset.", "还没有声音效果。可添加单个效果或选择预设。"}));
                return;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton(tight ? "Clear" : "Clear All")) ImGui::OpenPopup("Remove all effects?");
            tip({"Remove every effect from this bus. Use B in the mixer for a temporary comparison.", "删除这条总线的全部效果。临时比较请用混音台中的 B。"});
            if (confirm("Remove all effects?", {"Remove the whole chain and its settings?", "删除此总线的所有效果和参数？"}))
            {
                const auto before = as.saveBusLayoutJson(0);
                as.clearBusEffects(bus_idx);
                pushLayoutUndo("Clear DSP Chain", before);
                return;
            }
            if (count != as.getBusEffectCount(bus_idx)) return;
            for (int i = 0; i < count; ++i)
            {
                ImGui::PushID(i);
                ImGui::Separator();
                bool enabled = as.isBusEffectEnabled(bus_idx, i);
                if (ImGui::Checkbox("##enable", &enabled))
                {
                    const auto before = as.saveBusLayoutJson(0);
                    as.setBusEffectEnabled(bus_idx, i, enabled);
                    pushLayoutUndo("Toggle DSP Effect", before);
                }
                tip({"Turn only this effect on or off while keeping its settings.", "单独开启或关闭这个效果，保留调整过的参数。"});
                ImGui::SameLine();
                const auto type = as.getBusEffectType(bus_idx, i);
                const auto name = as.getBusEffectName(bus_idx, i);
                const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
                const bool open = ImGui::TreeNodeEx(name.c_str(), ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_NoTreePushOnOpen);
                tip(Audio::audioEffectHelp(type));
                if (ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x < right - 84.0f)
                    ImGui::SameLine(right - 80.0f);
                ImGui::BeginDisabled(i == 0);
                const bool up = ImGui::SmallButton("^");
                ImGui::EndDisabled();
                tip({"Process this effect earlier.", "提前处理此效果。"});
                ImGui::SameLine();
                ImGui::BeginDisabled(i + 1 == count);
                const bool down = ImGui::SmallButton("v");
                ImGui::EndDisabled();
                tip({"Process this effect later.", "推后处理此效果。"});
                ImGui::SameLine();
                const bool remove = ImGui::SmallButton("X");
                tip({"Remove this effect and its parameters. Undo to restore.", "移除此效果和参数，可撤销恢复。"});
                if (up || down || remove)
                {
                    const auto before = as.saveBusLayoutJson(0);
                    if (remove) as.removeBusEffect(bus_idx, i);
                    else as.moveBusEffect(bus_idx, i, i + (up ? -1 : 1));
                    pushLayoutUndo((remove ? "Remove DSP " : "Move DSP ") + name, before);
                    ImGui::PopID();
                    break;
                }
                if (open)
                {
                    for (const auto &d : as.getBusEffectParamDescriptors(bus_idx, i))
                    {
                        float val = as.getBusEffectParam(bus_idx, i, d.key);
                        const auto label = d.unit.empty() ? d.label : d.label + " (" + d.unit + ")";
                        const float avail = ImGui::GetContentRegionAvail().x;
                        const bool stack = ImGui::CalcTextSize(label.c_str()).x > avail * 0.49f;
                        if (stack)
                        {
                            ImGui::TextWrapped("%s", label.c_str());
                            tip(d.help);
                        }
                        const auto id = (stack ? "" : label) + "##" + d.key;
                        ImGui::SetNextItemWidth(stack ? avail : std::max(50.0f, avail * 0.48f - 6));
                        bool edited;
                        if (d.integer_step)
                        {
                            int n = static_cast<int>(std::lround(val));
                            edited = ImGui::SliderInt(id.c_str(), &n, int(d.min_value), int(d.max_value));
                            val = float(n);
                        }
                        else
                            edited = ImGui::SliderFloat(id.c_str(), &val, d.min_value, d.max_value, "%.2f",
                                                        d.logarithmic ? ImGuiSliderFlags_Logarithmic : 0);
                        trackEdit("Edit DSP " + name + "." + d.key);
                        if (edited) as.setBusEffectParam(bus_idx, i, d.key, val);
                        tip(d.help);
                    }
                }
                ImGui::PopID();
            }
        }

        void AudioMixerPanel::drawGuide()
        {
            const auto screen = ImGui::GetIO().DisplaySize;
            ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
            ImGui::SetNextWindowSize(ImVec2(std::min(520.0f, screen.x * 0.88f), std::min(470.0f, screen.y * 0.86f)));
            if (!ImGui::BeginPopup("Mixer guide")) return;
            ImGui::TextColored(ImVec4(0.35f, 0.88f, 1, 1), "Audio Mixer   /   Quick start");
            if (ImGui::GetFont()->FindGlyphNoFallback(0x58f0))
            {
                ImGui::SameLine();
                if (ImGui::SmallButton(prefer_chinese_ ? "English" : "中文")) prefer_chinese_ = !prefer_chinese_;
                tip({"Switch the guide and hover tips to Chinese.", "切换快速入门和悬停说明的语言。"});
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Close")) ImGui::CloseCurrentPopup();
            ImGui::Separator();
            auto line = [&](Audio::AudioHelpText text) { ImGui::TextWrapped("%s", localize(text)); };
            line({"A bus groups sounds. Set Output Bus on a player, then click Mixer to edit that group.",
                  "总线把一组声音放在一起调节。在播放器中选择 Output Bus，再点 Mixer 编辑这组声音。"});
            ImGui::Spacing();
            auto &as = engine_->audio();
            int idx = as.getBusIndex(selection_->inspectedAudioBus());
            if (idx < 0) idx = 0;
            std::string route = "Player";
            const int count = as.busCount();
            for (int n = 0; idx >= 0 && n < count; ++n)
            {
                route += "  ->  " + as.getBusName(idx);
                if (idx == 0) break;
                idx = as.getBusIndex(as.getBusSend(idx));
            }
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.40f, 0.86f, 0.72f, 1));
            ImGui::TextWrapped("%s  ->  Speakers", route.c_str());
            ImGui::PopStyleColor();
            line({"Select a bus to see its route here. Master is the final mix.",
                  "选中总线后，这里会显示它的输出路径。Master 汇总声音并送到播放设备。"});
            ImGui::Separator();
            line({"1. Balance music", "1. 单独调节背景音乐"});
            line({"In 3D, turn Monitor on. Drag Music up or down. M mutes, S solos and B skips effects. Double-click the fader for 0 dB.",
                  "在 3D 打开 Monitor，上下拖动 Music。M 静音，S 单独听，B 跳过效果。双击推子回到原音量。"});
            ImGui::Spacing();
            line({"2. Make space for dialogue", "2. 说话时自动降低音乐"});
            line({"Create Voice with + Bus. Route dialogue to it. Select Music > Ducking > Duck by > Voice. Try -10 dB Amount.",
                  "用 + Bus 新建 Voice，把对白送入该总线。选 Music，在 Ducking 的 Duck by 中选 Voice，将 Amount 设为 -10 dB。"});
            ImGui::Spacing();
            line({"3. Hear a cave echo", "3. 模拟山洞回声"});
            line({"Select SFX > Effects > + Add DSP > Freeverb Reverb. Raise Wet. Click Audition Bus to test and B to compare.",
                  "选 SFX，在 Effects 中用 + Add DSP 添加 Freeverb Reverb，调高 Wet。点 Audition Bus 试听，用 B 对比。"});
            ImGui::Spacing();
            line({"4. Muffle the mix on pause", "4. 暂停时让音乐变低沉"});
            line({"Add Low-Pass Filter to Music, disable it and save a Play snapshot. Enable it at 750 Hz and save Pause. Switch snapshots with Fade.",
                  "给 Music 添加 Low-Pass Filter，关闭它后保存 Play 快照。再开启并调到 750 Hz，保存 Pause 快照。用 Fade 调节切换时间。"});
            ImGui::Spacing();
            line({"5. Keep the setup", "5. 保存并复用"});
            line({"Layout > Save writes the .bus.json file. Save the scene next. Use Layout > Load in another scene to reuse it.",
                  "使用 Layout 中的 Save 写入 .bus.json 文件，再保存场景。其他场景可以用 Layout 中的 Load 加载该文件。"});
            ImGui::EndPopup();
        }
    } // namespace Editor
} // namespace Genesis
