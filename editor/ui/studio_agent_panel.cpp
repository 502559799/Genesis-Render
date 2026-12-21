#include "editor/ui/editor_app.hpp"
#include "editor/ui/editor_theme.hpp"

#include <chrono>
#include <filesystem>

namespace Genesis::Editor
{
    namespace fs = std::filesystem;
    using Op = Studio::AgentTask::Op;

    static void wrappedText(const std::string &text)
    {
        // Keep the full multi-line quote, independent of ImGui's printf buffer.
        ImGui::PushTextWrapPos(0.f);
        ImGui::TextUnformatted(text.data(), text.data() + text.size());
        ImGui::PopTextWrapPos();
    }

    void EditorApp::startAgent(Op op)
    {
        auto &s = studio_;
        if (s.running.valid()) return;
        if (op == Op::Providers)
        {
            // A status check can run before choosing a project or while reviewing
            // a quote. Cancelling it must leave the staged draft untouched.
            try
            {
                s.provider_query = std::make_shared<Studio::AgentTask>("", false, "");
                s.running = std::async(std::launch::async, [query = s.provider_query] {
                    return query->run(Op::Providers);
                });
                s.op = op;
            }
            catch (const std::exception &)
            {
                s.provider_query.reset();
                s.provider_status.emplace().error = "Could not start the provider query.";
            }
            return;
        }
        if (undo_redo_.isDirty()) return;
        s.error = false;
        s.message.clear();
        const bool local_background = op == Op::LocalBackground;
        const bool resume = op == Op::Resume || local_background || op == Op::Approve || op == Op::AcceptDesign;
        if (op == Op::Apply || resume)
        {
            if (!s.task || !s.review) return;
            const auto next = !s.review->design_review.empty() ? Op::AcceptDesign :
                              !s.review->approval.empty() ? Op::Approve :
                              s.review->resumable ? Op::Resume : Op::Apply;
            if (local_background && !s.review->can_local_background) return;
            if ((local_background ? Op::Resume : op) != next || (op == Op::Apply && s.review->files.empty())) return;
        }
        else
        {
            if (s.review) return;
            const std::string name = s.name;
            if (!s.editing && (!s.parent[0] || name.find_first_not_of(" \t\r\n") == std::string::npos ||
                name == "." || name == ".." || name.find_first_of("/\\:") != std::string::npos))
            {
                s.message = "Choose a parent folder and a new project name.";
                s.error = true;
                return;
            }
            const auto dest = s.editing ? fs::path(asset_root_) : fs::path(s.parent) / name;
            std::error_code ec;
            auto root = fs::absolute(dest, ec).lexically_normal();
            if (ec || (!s.editing && fs::exists(root, ec)))
            {
                s.error = true;
                s.message = "Choose a new directory. Existing games will not be overwritten.";
                return;
            }
            const auto rhi = engine_.config().backend;
            const char *backend = rhi == RHI::BackendType::Metal ? "metal" : rhi == RHI::BackendType::OpenGL ?
                                  "gl" : rhi == RHI::BackendType::Vulkan ? "vulkan" : "webgpu";
            using UI = Studio::AgentTask::UI;
            s.task = std::make_shared<Studio::AgentTask>(root.string(), !s.editing, backend,
                                                         s.external_art, s.visual_review, s.external_3d, s.auto_rig,
                                                         s.keep_checks, s.assembly_review,
                                                         s.editing && !s.edit_component_ui ? UI::Preserve : UI::Components);
            s.resetConsent(); // Only this task retains the options across continuations.
        }

        // Treat continuations as generation for cancellation (including shutdown).
        s.op = (resume || op == Op::Plan) ? Op::Generate : op;
        try
        {
            s.running = std::async(std::launch::async,
                [task = s.task, op, prompt = std::string(s.prompt), base = s.draft.archetype, bench = s.benchmark] {
                    return task->run(op, prompt, base, bench);
                });
            if (resume) s.review.reset();
            if (op == Op::Approve) s.provider_status.reset(); // Balances may change.
        }
        catch (const std::exception &)
        {
            if (!s.review) s.task.reset();
            s.error = true;
            s.message = "Could not start the Studio worker.";
        }
    }

    void EditorApp::pollAgent()
    {
        auto &s = studio_;
        if (!s.running.valid() || s.running.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        Studio::AgentTask::Result result;
        try { result = s.running.get(); }
        catch (...) { result.error = "The Studio worker stopped unexpectedly."; }
        if (s.op == Op::Providers)
        {
            if (!s.provider_query) return;
            s.provider_query.reset();
            s.provider_status = std::move(result);
            return;
        }
        if (!s.task) return; // Cancelled or a different scene was opened.
        if (!result.error.empty())
        {
            s.error = true;
            s.message = result.error;
            bottom_panels_.addLog(LogSeverity::Error, "Studio: " + result.error);
            if (result.resumable) s.review = std::move(result);
            else if (!s.review) s.task.reset();
            return;
        }
        if (s.op == Op::Generate || s.op == Op::Verify)
        {
            s.review = std::move(result);
            if (!s.review->design_review.empty())
                bottom_panels_.addLog(LogSeverity::Info, "Studio: review the design before building.");
            else if (!s.review->approval.empty())
                bottom_panels_.addLog(LogSeverity::Info, "Studio: review asset costs in AI Game Studio.");
            else
                bottom_panels_.addLog(LogSeverity::Success, "Studio: tests passed. Review the draft in AI Game Studio.");
            return;
        }
        auto path = (fs::path(s.task->root) / "scenes/main.scene.json").string();
        s.review.reset();
        s.task.reset();
        if (undo_redo_.isDirty() || !openSceneFrom(path))
        {
            s.message = "Saved to disk. Save any open edits separately, then reopen " + path;
            s.error = true;
            return;
        }
        workspace_ = WorkspaceTab::GamePreview;
        bottom_panels_.addLog(LogSeverity::Success, "Studio: " + path);
    }

    void EditorApp::drawAgentPanel()
    {
        auto &s = studio_;
        const bool busy = s.running.valid();
        const bool dirty = undo_redo_.isDirty();
        const float width = ImGui::GetContentRegionAvail().x;
        if (s.editing && !s.chat.turns.empty() && ImGui::CollapsingHeader("Conversation"))
        {
            ImGui::BeginChild("##turns", ImVec2(0, 135), true);
            for (auto it = s.chat.turns.rbegin(); it != s.chat.turns.rend(); ++it)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, Theme::kAccentBright);
                ImGui::TextWrapped("%s", it->first.c_str());
                ImGui::PopStyleColor();
                ImGui::TextWrapped("%s", it->second.c_str());
                ImGui::Separator();
            }
            ImGui::EndChild();
        }
        if (dirty) ImGui::TextColored(Theme::vec4(Theme::kWarning), "Save the current scene first (Cmd/Ctrl+S).");
        if (!s.message.empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, s.error ? Theme::kWarning : Theme::kSuccess);
            wrappedText(s.message);
            ImGui::PopStyleColor();
        }
        if (busy)
        {
            if (s.op == Op::Providers)
            {
                ImGui::TextDisabled("Checking provider status...");
                if (s.provider_query && ImGui::Button("Cancel query"))
                {
                    s.provider_query->cancel();
                    s.provider_query.reset();
                    s.provider_status.emplace().error = "Provider query cancelled.";
                }
                return;
            }
            if (!s.task) return;
            ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "%s",
                               s.op == Op::Apply ? "Applying reviewed files..." :
                               s.op == Op::Undo || s.op == Op::Redo ? "Restoring files..." : "Building a private draft...");
            const auto lines = s.task->progress();
            const auto start = lines.size() > 4 ? lines.size() - 4 : 0;
            for (auto i = start; i < lines.size(); ++i) ImGui::TextWrapped("%s", lines[i].c_str());
            if ((s.op == Op::Generate || s.op == Op::Verify) && ImGui::Button("Cancel draft"))
            {
                s.task->cancel();
                s.task.reset(); // Also ignore a result that finished just before Cancel.
                s.error = true;
                s.message = s.op == Op::Generate ? "Draft cancelled. Submitted work may still be billed." :
                                                   "Draft cancelled. No changes applied.";
            }
            if (start && ImGui::CollapsingHeader("Earlier steps"))
                for (size_t i = 0; i < start; ++i) ImGui::TextWrapped("%s", lines[i].c_str());
            return;
        }
        if (ImGui::Button("Check providers"))
        {
            startAgent(Op::Providers);
            return;
        }
        if (width > 445.f) ImGui::SameLine();
        ImGui::TextWrapped("Status only. May contact asset services.");
        if (s.provider_status && ImGui::CollapsingHeader("Provider status", ImGuiTreeNodeFlags_DefaultOpen))
        {
            const auto &status = *s.provider_status;
            if (!status.model.empty()) ImGui::TextWrapped("Language model: %s", status.model.c_str());
            if (!status.error.empty())
            {
                ImGui::PushStyleColor(ImGuiCol_Text, Theme::kWarning);
                wrappedText(status.error);
                ImGui::PopStyleColor();
            }
            else wrappedText(status.providers);
        }
        if (s.review)
        {
            const auto &r = *s.review;
            if (!r.design_review.empty())
            {
                ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "REVIEW GAME DESIGN");
                ImGui::TextWrapped("Compare each requirement with your prompt. Snapshot checks run on the project "
                                   "and package; manual checks still need your review.");
                ImGui::BeginChild("##design_review", ImVec2(0, 300), true);
                wrappedText(r.design_review);
                ImGui::EndChild();
                ImGui::TextWrapped("Continue with this design. External assets still require separate cost approval.");
                ImGui::BeginDisabled(dirty);
                const bool build = ImGui::Button("Generate & Test", ImVec2(166, 34));
                ImGui::EndDisabled();
                if (build)
                {
                    startAgent(Op::AcceptDesign);
                    return;
                }
                if (width > 340.f) ImGui::SameLine();
                if (ImGui::Button("Revise prompt", ImVec2(145, 34)))
                {
                    s.task.reset();
                    s.review.reset();
                    s.message = "Design discarded. Edit the prompt and reselect any external options.";
                }
                return;
            }
            const bool quote = !r.approval.empty();
            if (quote || r.resumable)
            {
                if (quote)
                {
                    ImGui::TextColored(Theme::vec4(Theme::kWarning), "REVIEW ASSET COSTS");
                    wrappedText(r.approval);
                    ImGui::Separator();
                    ImGui::TextWrapped("Approval continues generation and starts any listed paid work. Model charges "
                                       "are separate. Cancelling or discarding later may not reverse charges.");
                }
                else if (r.check_original)
                    ImGui::TextWrapped("Check the original task and download its result if ready. Nothing is resubmitted. "
                                       "Review and approve the new quote even if the remaining asset cost is zero.");
                else if (r.asset_retry)
                    ImGui::TextWrapped("Completed assets are kept in this draft. Review the retry cost before "
                                       "approving another attempt. Checking the cost does not retry the asset.");
                else
                    ImGui::TextWrapped("Completed steps are saved in this temporary draft. Resume sends the interrupted "
                                       "step again and may incur another charge. Discard to edit the prompt.");
                const bool offer_local = !quote && r.can_local_background;
                if (offer_local)
                    ImGui::TextWrapped("Use a local background to get a new quote without submitting paid work.");
                if (!quote) ImGui::TextWrapped("%s", s.prompt);
                const char *action = quote ? "Approve & continue" : r.check_original ? "Check original task" :
                                     r.asset_retry ? "Review retry cost" : "Resume draft";
                ImGui::BeginDisabled(dirty);
                const bool proceed = ImGui::Button(action, ImVec2(0, 33));
                if (offer_local && width > 410.f) ImGui::SameLine();
                const bool use_local = offer_local && ImGui::Button("Use local background", ImVec2(0, 33));
                ImGui::EndDisabled();
                if (proceed || use_local)
                {
                    startAgent(use_local ? Op::LocalBackground : quote ? Op::Approve : Op::Resume);
                    return;
                }
                if (width > (offer_local ? 560.f : 350.f)) ImGui::SameLine();
                if (ImGui::Button("Discard draft", ImVec2(134, 33)))
                {
                    s.task.reset();
                    s.review.reset();
                    s.message.clear();
                }
                return;
            }
            ImGui::TextColored(Theme::vec4(Theme::kSuccess), "PLAYTEST PASSED   /   Gameplay states matched");
            ImGui::TextWrapped("%s", r.summary.c_str());
            if (r.comparison.empty())
                game_center_.drawDraftPreview(engine_, r.preview);
            else if (ImGui::BeginTabBar("##visual_evidence"))
            {
                auto previewTab = [&](const char *label, const std::string &path) {
                    if (path.empty() || !ImGui::BeginTabItem(label)) return;
                    game_center_.drawDraftPreview(engine_, path);
                    ImGui::EndTabItem();
                };
                previewTab("Cover", r.preview);
                previewTab("Frames & assets", r.comparison);
                previewTab("Before repair", r.before);
                ImGui::EndTabBar();
            }
            if (!r.quality.empty()) wrappedText(r.quality);
            if (!r.criteria.empty() && ImGui::CollapsingHeader("Design & acceptance criteria"))
                wrappedText(r.criteria);
            if (!r.assembly.empty() && ImGui::CollapsingHeader("Asset assembly", ImGuiTreeNodeFlags_DefaultOpen))
                wrappedText(r.assembly);
            if (!r.files.empty())
            {
                if (s.editing && s.chat.redo_count)
                    ImGui::TextWrapped("Applying this draft will clear %zu redo step(s).", s.chat.redo_count);
                ImGui::BeginDisabled(dirty);
                ImGui::PushStyleColor(ImGuiCol_Button, Theme::kAccentDim);
                if (ImGui::Button("Apply & Play", ImVec2(155, 33))) startAgent(Op::Apply);
                ImGui::PopStyleColor();
                ImGui::EndDisabled();
                if (width > 310.f) ImGui::SameLine();
            }
            if (ImGui::Button(r.files.empty() ? "Done" : "Discard draft", ImVec2(134, 33)))
            {
                s.task.reset();
                s.review.reset();
                s.message.clear();
                return;
            }
            ImGui::TextWrapped("%zu files   /   %s", r.files.size(), s.task->root.c_str());
            if (ImGui::CollapsingHeader("Files & test results"))
            {
                for (const auto &name : r.files) ImGui::BulletText("%s", name.c_str());
                ImGui::TextWrapped("%s", r.test.c_str());
                for (const auto &line : s.task->progress()) ImGui::TextWrapped("%s", line.c_str());
            }
            if (!r.diff.empty())
            {
                ImGui::BeginChild("##agent_diff", ImVec2(0, 160), true, ImGuiWindowFlags_HorizontalScrollbar);
                ImGui::TextUnformatted(r.diff.c_str());
                ImGui::EndChild();
            }
            return;
        }
        ImGui::TextUnformatted(s.editing ? "What should change?" : "What do you want to play?");
        ImGui::InputTextMultiline("##game_request", s.prompt, sizeof(s.prompt), ImVec2(-1, 82));
        ImGui::TextWrapped("Review design sends this brief, recent turns, game design, Lua, scene and prefab text to your model. "
                           "Text billing starts here. You review the plan before assets, implementation and playtests.");
        if (s.editing)
        {
            ImGui::Checkbox("Edit or migrate UI", &s.edit_component_ui);
            ImGui::TextWrapped("%s", s.edit_component_ui
                ? "Allow changes to authored layouts and UI prefabs. Move script menus and HUD into scene widgets."
                : "Keep existing scene layouts and prefabs. Older script-based menus do not need to migrate.");
        }
        else
            ImGui::TextWrapped("Scene UI: edit menus and HUD in the 2D workspace. Lua handles events and state.");
        if (s.editing && !s.chat.turns.empty())
        {
            ImGui::Checkbox("Keep previous checks", &s.keep_checks);
            ImGui::TextWrapped("Replay up to 3 earlier turns on this edit. Uncheck only when replacing old behavior.");
        }
        ImGui::Checkbox("Also run four-backend Bench", &s.benchmark);
        ImGui::Checkbox("External artwork (may cost extra)", &s.external_art);
        if (s.external_art)
            ImGui::TextWrapped("Send descriptions for 2D artwork and this draft's concept images to your image provider.");
        if (ImGui::Checkbox("External 3D (may cost extra)", &s.external_3d) && !s.external_3d)
            s.auto_rig = false;
        ImGui::BeginDisabled(!s.external_3d);
        ImGui::Checkbox("Auto-rig (humanoids)", &s.auto_rig);
        ImGui::EndDisabled();
        if (s.external_3d)
            ImGui::TextWrapped("Send model descriptions to the 3D service. With External artwork, it also receives "
                               "concept images generated in this draft only. Rigging may cost extra.");
        if (s.external_art || s.external_3d)
            ImGui::TextWrapped("Paid assets require separate approval for this draft. Verify & Cover remains offline.");
        if (ImGui::Checkbox("Visual review (may cost extra)", &s.visual_review) && !s.visual_review)
            s.assembly_review = false;
        if (s.visual_review)
        {
            ImGui::Checkbox("Compare frames & assets", &s.assembly_review);
            ImGui::TextWrapped("Sends the brief, design and %s to your image-capable model. "
                               "Up to two reviews and one targeted revision. Skipped for camera games.",
                               s.assembly_review ? "two gameplay frames, this draft's generated PNG thumbnails "
                                                   "(including concepts), roles, parts and projected model bounds"
                                                 : "one gameplay screenshot");
        }
        ImGui::BeginDisabled(dirty);
        ImGui::BeginDisabled(!s.prompt[0]);
        ImGui::PushStyleColor(ImGuiCol_Button, Theme::kAccentDim);
        if (ImGui::Button("Review design", ImVec2(166, 34))) startAgent(Op::Plan);
        ImGui::PopStyleColor();
        ImGui::EndDisabled();
        if (s.editing)
        {
            if (width > 385.f) ImGui::SameLine();
            if (ImGui::Button("Verify & Cover", ImVec2(158, 34))) startAgent(Op::Verify);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Local only. Test the saved game, update its Game Center cover and verify a .gpkg.");
            auto restore = [&](Op op, size_t count, const char *label, const char *popup) {
                if (!count) return;
                if (ImGui::Button(label, ImVec2(154, 34))) ImGui::OpenPopup(popup);
                if (ImGui::BeginPopupModal(popup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
                {
                    ImGui::TextWrapped("%s one Studio update, including any changed assets, cover and package?",
                                       op == Op::Undo ? "Undo" : "Redo");
                    if (ImGui::Button("Restore"))
                    {
                        startAgent(op);
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
                    ImGui::EndPopup();
                }
            };
            if (s.chat.undo_count || s.chat.redo_count)
            {
                ImGui::TextDisabled("Studio history: %zu undo / %zu redo", s.chat.undo_count, s.chat.redo_count);
                restore(Op::Undo, s.chat.undo_count, "Restore previous", "Undo Studio update?");
                if (s.chat.undo_count && s.chat.redo_count && width > 326.f) ImGui::SameLine();
                restore(Op::Redo, s.chat.redo_count, "Redo update", "Redo Studio update?");
            }
        }
        ImGui::EndDisabled();
        ImGui::TextDisabled("Genesis Skill  /  CLI  /  MCP  /  Player");
    }
}
