#include "editor/ui/editor_app.hpp"
#include "editor/ui/editor_theme.hpp"
#include "game/project_manifest.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

namespace Genesis::Editor
{
    namespace fs = std::filesystem;

    void EditorApp::bindStudioProject(bool keep_game_scene)
    {
        game_center_.cancelExport();
        if (game_scene_ && !keep_game_scene) preview_playback_.onGameReplaced(engine_);
        auto &s = studio_;
        if (s.task && s.running.valid() &&
            (s.op == Studio::AgentTask::Op::Generate || s.op == Studio::AgentTask::Op::Verify))
            s.task->cancel();
        if (s.provider_query) s.provider_query->cancel();
        s.provider_query.reset();
        s.provider_status.reset();
        s.task.reset();
        s.review.reset();
        s.resetConsent();
        s.chat = {};
        s.project = {};
        s.tunable = Studio::read(current_scene_path_, s.project);
        // Resolve once per project binding, never during viewport painting.
        viewport_2d_.designSize = {1280, 720};
        Game::ProjectManifest manifest;
        std::error_code ec;
        if (!current_scene_path_.empty() &&
            fs::is_regular_file(fs::path(asset_root_) / "genesis.project.json", ec) &&
            Game::ProjectManifest::loadFromPath(asset_root_, manifest))
        {
            if (manifest.window_width && manifest.window_height)
                viewport_2d_.designSize = {float(manifest.window_width), float(manifest.window_height)};
            if (!s.tunable && manifest.script_language == "lua" && manifest.entry_scene == "scenes/main.scene.json" &&
                fs::equivalent(current_scene_path_, manifest.resolvedEntryScene(), ec))
            {
                s.project.scene = current_scene_path_;
                s.project.design.archetype = manifest.archetype;
                s.use_agent = true;
            }
        }
        s.editing = !s.project.scene.empty();
        game_scene_ = s.editing || keep_game_scene;
        if (s.editing) s.chat = Studio::conversation(asset_root_);
        s.draft = s.project.design;
        s.prompt[0] = '\0';
        s.applied_prompt.clear();
        s.message.clear();
        s.error = s.pending_play = false;
    }

    void EditorApp::handleGameCenterAction()
    {
        auto action = std::move(game_action_);
        game_action_ = {};
        if (undo_redo_.isDirty() || studio_.running.valid() || studio_.review) return;
        if (action.kind == GameCenter::Action::NewGame)
        {
            studio_.editing = false;
            studio_.resetConsent();
            studio_.provider_status.reset();
            studio_.draft = {};
            studio_.prompt[0] = '\0';
            studio_.applied_prompt.clear();
            studio_.message.clear();
            workspace_ = WorkspaceTab::GameStudio;
            return;
        }
        if (!openSceneFrom(action.path))
        {
            if (!open_import_error_dialog_)
            {
                open_import_error_dialog_ = true;
                import_error_msg_ = "Could not open this game. Check Output for details.";
            }
            return;
        }
        if (action.kind == GameCenter::Action::Play)
        {
            game_scene_ = true;
            workspace_ = WorkspaceTab::GamePreview;
        }
        else if (studio_.editing) workspace_ = WorkspaceTab::GameStudio;
    }

    void EditorApp::requestPackageExport()
    {
        if (workspace_ == WorkspaceTab::GameStudio && (!studio_.editing || studio_.hasDraft()))
        {
            studio_.message = "Create or update the game before exporting it.";
            studio_.error = true;
            return;
        }
        const fs::path root(asset_root_);
        const auto name = studio_.project.scene.empty() ? "particles_replica" : root.filename().string();
        const auto dest = root / "packages" / (name + ".gpkg");
        std::snprintf(dialog_path_buf_, sizeof(dialog_path_buf_), "%s", dest.string().c_str());
        export_staging_buf_[0] = '\0';
        open_export_dialog_ = true;
    }

    void EditorApp::applyStudioProject()
    {
        auto &s = studio_;
        s.pending_play = false;
        s.error = true;
        if (undo_redo_.isDirty())
        {
            s.message = "Save the current scene before switching or restarting a project.";
            return;
        }
        Studio::Project project = s.project;
        if (s.editing)
        {
            if (!Studio::revise(project, s.draft, s.message)) return;
            s.project = project;
        }
        else
        {
            const std::string name(s.name);
            if (!s.parent[0] || name.empty() || name == "." || name == ".." || name.find_first_of("/\\:") != std::string::npos)
            {
                s.message = "Enter a single project name and a parent folder.";
                return;
            }
            const auto dir = fs::path(s.parent) / name;
            if (!Studio::create(dir.string(), name, s.draft, project, s.message)) return;
        }

        if (!openSceneFrom(project.scene))
        {
            s.message = "Saved but could not open " + project.scene + ". See Output.";
            return;
        }
        workspace_ = WorkspaceTab::GamePreview;
        bottom_panels_.addLog(LogSeverity::Success, "Game Studio: " + project.scene);
        for (const auto &t : Studio::templates)
            if (t.id == project.design.archetype) bottom_panels_.addLog(LogSeverity::Info, t.controls);
    }

    void EditorApp::drawGameStudio()
    {
        if (game_center_.exporting())
        {
            ImGui::TextWrapped("Finish the export or stop the browser preview in Game Center.");
            if (ImGui::Button("Game Center")) workspace_ = WorkspaceTab::GameLibrary;
            return;
        }
        auto &s = studio_;
        if (!s.parent[0] && !ImGui::GetIO().WantTextInput)
        {
            const char *home = std::getenv("HOME");
            if (!home) home = std::getenv("USERPROFILE");
            const auto folder = fs::path(home ? home : ".") / "GenesisGames";
            std::snprintf(s.parent, sizeof(s.parent), "%s", folder.string().c_str());
        }

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22, 18));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(9, 8));
        ImGui::BeginChild("##studio", ImVec2(0, 0), false, ImGuiWindowFlags_AlwaysUseWindowPadding);
        const float width = ImGui::GetContentRegionAvail().x;
        ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "AI GAME STUDIO");
        ImGui::SameLine();
        ImGui::TextDisabled(" /  %s", s.editing ? "Current project" : "New Lua project");
        ImGui::BeginDisabled(s.running.valid() || s.review.has_value());
        if (!s.project.scene.empty())
        {
            if (width > 540.f) ImGui::SameLine(width - 138.f);
            if (ImGui::SmallButton(s.editing ? "New game..." : "Edit current game"))
            {
                s.editing = !s.editing;
                s.resetConsent();
                s.provider_status.reset();
                s.draft = s.editing ? s.project.design : Studio::Design{};
                s.message.clear();
                s.prompt[0] = '\0';
                s.applied_prompt.clear();
                if (s.editing && !s.tunable) s.use_agent = true;
            }
        }
        ImGui::Separator();
        ImGui::BeginDisabled(s.editing && !s.tunable);
        if (ImGui::RadioButton("Local templates", !s.use_agent))
        {
            s.use_agent = false;
            s.resetConsent();
            s.provider_status.reset();
            s.message.clear();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::RadioButton("Game Agent", s.use_agent))
        {
            s.use_agent = true;
            s.message.clear();
            s.applied_prompt.clear();
            s.draft = s.editing ? s.project.design : Studio::Design{};
        }
        if (width > 420.f)
        {
            ImGui::SameLine(width - 116);
            if (ImGui::SmallButton("Game Center")) workspace_ = WorkspaceTab::GameLibrary;
        }
        if (s.editing)
        {
            ImGui::TextUnformatted(current_scene_name_.c_str());
            if (!s.use_agent)
                ImGui::TextWrapped("Only scripts/lib/studio.lua will change. Choose Game Agent to edit gameplay or scenes.");
        }
        else
        {
            ImGui::TextUnformatted("Project name");
            ImGui::SetNextItemWidth(-1);
            ImGui::InputText("##name", s.name, sizeof(s.name));
            ImGui::TextUnformatted("Create a new folder inside");
            ImGui::SetNextItemWidth(-1);
            ImGui::InputText("##parent", s.parent, sizeof(s.parent));
        }

        ImGui::EndDisabled();
        if (s.use_agent)
        {
            drawAgentPanel();
            ImGui::EndChild();
            ImGui::PopStyleVar(2);
            return;
        }
        ImGui::Spacing();
        ImGui::TextUnformatted(s.editing ? "Describe a settings change" : "Describe a game or choose a template");
        const bool inline_button = width > 375.f;
        ImGui::SetNextItemWidth(inline_button ? -147.f : -1.f);
        bool submit = ImGui::InputTextWithHint("##prompt", s.editing ? "e.g. Faster, ocean palette, 20 points" :
                                               "e.g. A fast forest platformer. English or Chinese.",
                                               s.prompt, sizeof(s.prompt), ImGuiInputTextFlags_EnterReturnsTrue);
        if (inline_button) ImGui::SameLine();
        ImGui::BeginDisabled(!s.pendingPrompt());
        submit |= ImGui::Button("Apply prompt", ImVec2(138, 0));
        ImGui::EndDisabled();
        if (submit && s.pendingPrompt())
        {
            const auto plan = Studio::propose(s.prompt, s.draft, s.editing);
            s.error = !plan.changed;
            s.draft = plan.design;
            s.message = plan.message;
            s.applied_prompt = s.prompt;
        }
        if (!s.message.empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, s.error ? Theme::kWarning : Theme::kSuccess);
            ImGui::TextWrapped("%s", s.message.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::Spacing();
        // Leave room for the labels on narrow, docked viewports.
        const Studio::Template *selected = nullptr;
        const int columns = std::clamp(int((width + 9.f) / 133.f), 1, int(Studio::templates.size()));
        const float card_w = (width + 9.f) / columns - 9.f;
        for (size_t i = 0; i < Studio::templates.size(); ++i)
        {
            const auto &t = Studio::templates[i];
            const bool active = s.draft.archetype == t.id;
            if (i % columns) ImGui::SameLine();
            ImGui::BeginDisabled(s.editing && !active);
            auto origin = ImGui::GetCursorScreenPos();
            ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(.5f, .89f));
            ImGui::PushStyleColor(ImGuiCol_Button, active ? Theme::kSelection : Theme::kBgElevated);
            if (ImGui::Button(t.title.c_str(), ImVec2(card_w, 70.f))) s.draft.archetype = t.id;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", t.controls.c_str());
            const bool spatial = t.id.rfind("3d_", 0) == 0;
            const auto icon = spatial ? EditorIcon::Mesh : t.id == "2d_top_down" ? EditorIcon::Particles :
                              t.id == "2d_memory" || t.id == "2d_platformer" ? EditorIcon::Grid :
                              t.id == "2d_ui_card" ? EditorIcon::Sprite2D : EditorIcon::Sparkles;
            const auto tint = spatial ? Theme::kNode3D : icon == EditorIcon::Sparkles ? Theme::kNodeVfx :
                              icon == EditorIcon::Grid ? Theme::kNodeAudio : Theme::kAccentBright;
            Theme::drawIcon(ImGui::GetWindowDrawList(), icon, {origin.x + card_w * .5f, origin.y + 23.f},
                            22.f, ImGui::GetColorU32(tint));
            ImGui::PopStyleColor();
            ImGui::PopStyleVar();
            ImGui::EndDisabled();
            if (s.draft.archetype == t.id) selected = &t;
        }
        if (selected)
        {
            ImGui::TextWrapped("%s", selected->controls.c_str());
            if (ImGui::TreeNode("Template modules"))
            {
                for (const auto &name : selected->modules)
                    ImGui::TextWrapped("lib.%s  /  %s", name.c_str(), Studio::moduleDescription(name).c_str());
                ImGui::TreePop();
            }
        }
        ImGui::Spacing();
        if (ImGui::BeginTable("##settings", width >= 575.f ? 4 : (width > 300.f ? 2 : 1), ImGuiTableFlags_SizingStretchSame))
        {
            auto field = [](const char *name) {
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", name);
                ImGui::SetNextItemWidth(-1.f);
            };
            field("Palette");
            if (ImGui::BeginCombo("##theme", s.draft.theme.c_str()))
            {
                for (const auto *theme : Studio::themes)
                    if (ImGui::Selectable(theme, theme == s.draft.theme)) s.draft.theme = theme;
                ImGui::EndCombo();
            }
            field("Speed");
            ImGui::SliderFloat("##speed", &s.draft.speed, .5f, 2.f, "%.2fx", ImGuiSliderFlags_AlwaysClamp);
            field("Difficulty");
            ImGui::SliderFloat("##difficulty", &s.draft.difficulty, .5f, 2.f, "%.2fx", ImGuiSliderFlags_AlwaysClamp);
            field("Reward");
            ImGui::SliderInt("##points", &s.draft.points, 1, 100, "%d pts", ImGuiSliderFlags_AlwaysClamp);
            ImGui::EndTable();
        }
        ImGui::Spacing();
        ImGui::Separator();
        if (undo_redo_.isDirty())
            ImGui::TextColored(Theme::vec4(Theme::kWarning), "Save your scene first (Cmd/Ctrl+S).");
        else if (s.pendingPrompt())
            ImGui::TextDisabled("Apply or clear the prompt before playing.");
        else if (s.editing)
            ImGui::TextWrapped("%s", s.project.scene.c_str());
        else
            ImGui::TextWrapped("%s / %s", s.parent, s.name);
        ImGui::BeginDisabled(undo_redo_.isDirty() || s.pendingPrompt() || s.running.valid());
        ImGui::PushStyleColor(ImGuiCol_Button, Theme::kAccentDim);
        if (ImGui::Button(s.editing ? "Update & Play" : "Create & Play", ImVec2(168, 34)))
            s.pending_play = true;
        ImGui::PopStyleColor();
        ImGui::EndDisabled();
        if (s.editing)
        {
            if (width > 390) ImGui::SameLine();
            if (ImGui::Button("Reset draft", ImVec2(117, 34)))
            {
                s.draft = s.project.design;
                s.message.clear();
                s.prompt[0] = '\0';
                s.applied_prompt.clear();
            }
            if (width > 520) ImGui::SameLine();
            const bool unapplied = s.hasDraft();
            ImGui::BeginDisabled(unapplied);
            if (ImGui::Button("Export .gpkg", ImVec2(132, 34))) requestPackageExport();
            ImGui::EndDisabled();
            if (unapplied) ImGui::TextDisabled("Update & Play to include changes in your export.");
        }
        ImGui::EndChild();
        ImGui::PopStyleVar(2);
    }
}
