/*
 * Genesis Render Editor - Bottom Dock Panels
 */
#include "editor/ui/bottom_panels.hpp"
#include "assets/asset_pipeline.hpp"
#include "editor/bridge/scene_io_bridge.hpp"
#include "editor/core/editor_meta.hpp"
#include "editor/core/component_registry.hpp"
#include "editor/ui/editor_theme.hpp"
#include "particles/particle_system.hpp"
#include "particles/vfx_asset.hpp"

#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>

namespace Genesis
{
    namespace Editor
    {
        void BottomPanels::initialize(Engine *engine, SelectionManager *selection, UndoRedoManager *undo_redo)
        {
            engine_ = engine;
            selection_ = selection;
            undo_redo_ = undo_redo;
            animation_editor_.initialize(engine, selection, undo_redo);
            animation_editor_.onSaveAnimGraph = [this](ECS::Entity e) {
                if (onSaveAnimGraph) onSaveAnimGraph(e);
            };
            animation_editor_.onLog = [this](const std::string &msg, int sev) {
                addLog((LogSeverity)sev, msg);
            };
            nav_bt_editor_.initialize(engine, selection, undo_redo);
            nav_bt_editor_.onSaveBehaviorTree = [this](ECS::Entity e) {
                if (onSaveBehaviorTree) onSaveBehaviorTree(e);
            };
            nav_bt_editor_.onLog = [this](const std::string &msg, int sev) {
                addLog((LogSeverity)sev, msg);
            };
            audio_mixer_.initialize(engine, selection, undo_redo);
            audio_mixer_.onLog = [this](const std::string &msg, int sev) {
                addLog((LogSeverity)sev, msg);
            };
            frame_ms_ring_.assign(160, 16.6f);
            if (engine_ && engine_->device())
            {
                addLog(LogSeverity::Info, "Genesis Editor initialized on RHI backend: " +
                                              std::string(RHI::backendTypeName(engine_->device()->backend())));
            }
        }

        void BottomPanels::shutdown()
        {
            ai_gen_.waitIdle();
            if (ext3d_worker_.joinable()) ext3d_worker_.join();
            ext3d_busy_.store(false);
            engine_ = nullptr;
        }

        void BottomPanels::addLog(LogSeverity sev, const std::string &msg)
        {
            std::time_t t = std::time(nullptr);
            std::tm tm_val{};
#if defined(_WIN32)
            localtime_s(&tm_val, &t);
#else
            localtime_r(&t, &tm_val);
#endif
            char ts[16];
            std::snprintf(ts, sizeof(ts), "%02d:%02d:%02d", tm_val.tm_hour, tm_val.tm_min, tm_val.tm_sec);
            logs_.push_back({sev, ts, msg});
            if (logs_.size() > 500) logs_.pop_front();
        }

        void BottomPanels::applyParametricMotionsAt(float t_seconds)
        {
            if (!engine_) return;
            ECS::World &world = engine_->world();
            for (ECS::Entity e : world.entities())
            {
                const auto *m = metaOf(world, e);
                auto *tc = world.getComponent<ECS::TransformComponent>(e);
                if (!m || !tc || !m->motion.enabled) continue;

                const float ang = t_seconds * m->motion.angular_speed + m->motion.phase;
                const float bob = std::sin(t_seconds * m->motion.bob_speed + m->motion.bob_phase) * m->motion.bob_amplitude;
                tc->position = Math::Vec3(
                    m->motion.center.x + std::sin(ang) * m->motion.radius_x,
                    m->motion.center.y + bob,
                    m->motion.center.z + std::cos(ang) * m->motion.radius_z);
                if (std::fabs(m->motion.yaw_deg_per_sec) > 1e-4f)
                    tc->setEulerDegrees(0.0f, m->motion.yaw_deg_per_sec * t_seconds, 0.0f);
                tc->local_dirty = true;
            }
        }

        void BottomPanels::tick(float dt, bool simulation_playing)
        {
            if (!engine_) return;
            if (!frame_ms_ring_.empty())
            {
                frame_ms_ring_[frame_ms_head_] = (float)engine_->frameTimeMs();
                frame_ms_head_ = (frame_ms_head_ + 1) % frame_ms_ring_.size();
            }

            if (simulation_playing)
            {
                timeline_time_ += dt;
                if (timeline_loop_ && timeline_time_ > timeline_duration_)
                    scrubTimelineTo(0.0f);
                else
                    applyParametricMotionsAt(timeline_time_);
            }

            AI::SceneGenerationResult ai_res;
            if (ai_gen_.pollCompleted(ai_res))
            {
                if (ai_res.ok && !ai_res.scene_json.empty())
                {
                    ai_status_msg_ = ai_res.summary + " (" + ai_res.model_used + ", " +
                                     std::to_string((int)ai_res.elapsed_ms) + " ms)";
                    addLog(LogSeverity::Success, "AI Copilot synthesized '" + ai_res.scene_name +
                                                     "' (" + std::to_string(ai_res.entity_count) + " entities)");
                    if (onApplyAiScene) onApplyAiScene(ai_res.scene_json);
                }
                else
                {
                    ai_status_msg_ = "Error: " + ai_res.error;
                    addLog(LogSeverity::Error, "AI Copilot error: " + ai_res.error);
                }
            }

            if (ext3d_done_.exchange(false))
            {
                AI::External3DResult mres;
                std::string rel_path, node_name;
                bool replace_sel = false;
                {
                    std::lock_guard<std::mutex> lock(ext3d_mutex_);
                    mres = ext3d_result_;
                    rel_path = ext3d_rel_path_;
                    node_name = ext3d_node_name_;
                    replace_sel = ext3d_replace_sel_;
                    ext3d_progress_.clear();
                }
                if (mres.ok)
                {
                    if (mres.quota_after >= 0) ai_ext3d_quota_ = mres.quota_after;
                    ai_status_msg_ = "Generated 3D GLB -> " + rel_path + " (" +
                                     std::to_string(mres.triangles) + " tris)";
                    addLog(LogSeverity::Success, "AI 3D Asset ready: " + rel_path + " (" +
                                                     std::to_string(mres.triangles) + " tris, " + mres.provider_used + ")");
                    if (onSpawnAiModel) onSpawnAiModel(rel_path, node_name, replace_sel);
                }
                else
                {
                    ai_status_msg_ = "3D Asset Error: " + mres.error;
                    addLog(LogSeverity::Error, "AI 3D Asset failed: " + mres.error);
                }
            }
        }

        void BottomPanels::scrubTimelineTo(float target_seconds)
        {
            if (!engine_) return;
            target_seconds = std::clamp(target_seconds, 0.0f, 30.0f);
            timeline_time_ = target_seconds;

            ECS::World &world = engine_->world();
            // Surface curves and analytic motions can seek directly. Only
            // particle/trail state depends on the intervening simulation steps.
            bool replay = false;
            if (engine_->hasParticles())
            {
                for (ECS::Entity e : world.entities())
                {
                    if (!world.hasComponent<ECS::ParticleEmitterComponent>(e) &&
                        !world.hasComponent<ECS::TrailRendererComponent>(e)) continue;
                    if (!replay) applyParametricMotionsAt(0.0f);
                    replay = true;
                    engine_->particles().restart(world, e);
                }
            }
            auto *transforms = world.scheduler().find("TransformSystem");
            if (!replay)
            {
                applyParametricMotionsAt(target_seconds);
                if (transforms) transforms->update(world, 0.f);
                return;
            }
            const float kStep = 1.0f / 60.0f;
            float sim_t = 0.0f;
            while (sim_t + 1e-5f < target_seconds)
            {
                const float dt = std::min(kStep, target_seconds - sim_t);
                sim_t += dt;
                applyParametricMotionsAt(sim_t);
                if (transforms) transforms->update(world, dt);
                engine_->particles().update(world, dt);
            }
            applyParametricMotionsAt(target_seconds);
        }

        void BottomPanels::draw(bool &io_simulation_playing, std::function<void()> on_restart_sim)
        {
            drawOutputConsole();
            drawVfxTimeline(io_simulation_playing, on_restart_sim);
            animation_editor_.draw(io_simulation_playing, on_restart_sim);
            nav_bt_editor_.draw(io_simulation_playing, on_restart_sim);
            audio_mixer_.draw();
            drawHistoryPanel();
            drawDebuggerPanel();
            drawResourcesPanel();
            drawAiCopilotPanel();
        }

        void BottomPanels::drawOutputConsole()
        {
            if (!ImGui::Begin("Output"))
            {
                ImGui::End();
                return;
            }
            if (ImGui::SmallButton("Clear")) logs_.clear();
            ImGui::SameLine();
            ImGui::Checkbox("Auto-scroll", &auto_scroll_log_);
            ImGui::SameLine();
            char fbuf[128] = {};
            std::snprintf(fbuf, sizeof(fbuf), "%s", log_filter_.c_str());
            ImGui::SetNextItemWidth(220.0f);
            if (ImGui::InputTextWithHint("##log_flt", "Filter logs...", fbuf, sizeof(fbuf)))
                log_filter_ = fbuf;

            ImGui::Separator();
            ImGui::BeginChild("##log_scroll", ImVec2(0, 0), false);
            for (const auto &entry : logs_)
            {
                if (!log_filter_.empty() && entry.message.find(log_filter_) == std::string::npos)
                    continue;
                ImU32 col = Theme::kText;
                if (entry.severity == LogSeverity::Success) col = Theme::kSuccess;
                else if (entry.severity == LogSeverity::Warning) col = Theme::kWarning;
                else if (entry.severity == LogSeverity::Error) col = Theme::kDanger;

                ImGui::TextDisabled("[%s]", entry.timestamp.c_str());
                ImGui::SameLine();
                ImGui::TextColored(Theme::vec4(col), "%s", entry.message.c_str());
            }
            if (auto_scroll_log_ && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 10.0f)
                ImGui::SetScrollHereY(1.0f);
            ImGui::EndChild();
            ImGui::End();
        }

        void BottomPanels::drawHistoryPanel()
        {
            if (!ImGui::Begin("History"))
            {
                ImGui::End();
                return;
            }
            if (!undo_redo_)
            {
                ImGui::End();
                return;
            }

            ImGui::BeginDisabled(!undo_redo_->canUndo());
            if (ImGui::Button("Undo (Cmd+Z)")) undo_redo_->undo();
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(!undo_redo_->canRedo());
            if (ImGui::Button("Redo (Cmd+Shift+Z)")) undo_redo_->redo();
            ImGui::EndDisabled();
            ImGui::Separator();

            ImGui::BeginChild("##hist_list", ImVec2(0, 0), false);
            const size_t cur = undo_redo_->cursor();
            if (ImGui::Selectable("0. Initial Scene State", cur == 0))
                undo_redo_->jumpTo(0);

            const auto &entries = undo_redo_->entries();
            for (size_t i = 0; i < entries.size(); ++i)
            {
                const size_t target_cur = i + 1;
                const bool is_current = (cur == target_cur);
                const bool undone = (target_cur > cur);
                if (undone) ImGui::PushStyleColor(ImGuiCol_Text, Theme::kTextDisabled);
                char row[256];
                std::snprintf(row, sizeof(row), "%zu. %s", target_cur, entries[i].label.c_str());
                if (ImGui::Selectable(row, is_current))
                    undo_redo_->jumpTo(target_cur);
                if (undone) ImGui::PopStyleColor();
            }
            ImGui::EndChild();
            ImGui::End();
        }

        void BottomPanels::drawVfxTimeline(bool &io_playing, std::function<void()> on_restart_sim)
        {
            if (!ImGui::Begin("VFX Timeline"))
            {
                ImGui::End();
                return;
            }

            if (Theme::iconToolbarButton("##tl_play", io_playing ? EditorIcon::Pause : EditorIcon::Play,
                                         io_playing, io_playing ? "Pause Simulation" : "Play Simulation", 24.0f))
            {
                io_playing = !io_playing;
            }
            ImGui::SameLine();
            if (Theme::iconToolbarButton("##tl_restart", EditorIcon::Restart, false, "Restart VFX & Motions (t = 0)", 24.0f))
            {
                timeline_time_ = 0.0f;
                if (on_restart_sim) on_restart_sim();
                scrubTimelineTo(0.0f);
            }
            ImGui::SameLine();
            if (ImGui::Button("+1/60s"))
            {
                io_playing = false;
                scrubTimelineTo(timeline_time_ + (1.0f / 60.0f));
            }
            ImGui::SameLine();
            if (ImGui::Button("Burst All"))
            {
                engine_->world().each<ECS::ParticleEmitterComponent>([&](ECS::Entity e, ECS::ParticleEmitterComponent &pe) {
                    if (pe.enabled) engine_->particles().burst(engine_->world(), e, 32);
                });
            }
            if (onSpawnVfxTemplate)
            {
                ImGui::SameLine();
                if (ImGui::Button("+ VFX Combo")) ImGui::OpenPopup("##vfx_combo_popup");
                if (ImGui::BeginPopup("##vfx_combo_popup"))
                {
                    for (uint32_t i = 0; i < Particles::kVfxTemplateCount; ++i)
                    {
                        const auto tpl = (Particles::VfxTemplate)i;
                        if (ImGui::MenuItem(Particles::vfxTemplateName(tpl)))
                            onSpawnVfxTemplate((int)i);
                    }
                    ImGui::EndPopup();
                }
            }
            if (onSaveAsVfx && selection_ && !selection_->empty())
            {
                const ECS::Entity prim = selection_->primaryEntity(engine_->world());
                if (prim.valid() && (engine_->world().hasComponent<ECS::ParticleEmitterComponent>(prim) ||
                                     engine_->world().hasComponent<ECS::TrailRendererComponent>(prim)))
                {
                    ImGui::SameLine();
                    if (ImGui::Button("Save .vfx.json")) onSaveAsVfx(prim);
                }
            }
            ImGui::SameLine();
            ImGui::Checkbox("Loop", &timeline_loop_);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(90.0f);
            ImGui::DragFloat("Duration", &timeline_duration_, 0.25f, 1.0f, 30.0f, "%.1f s");

            ImGui::SameLine();
            ImGui::SetNextItemWidth(std::max(140.0f, ImGui::GetContentRegionAvail().x - 16.0f));
            float scrub = timeline_time_;
            if (ImGui::SliderFloat("##vfx_scrub", &scrub, 0.0f, timeline_duration_, "Scrub  t = %.2f s"))
            {
                io_playing = false;
                scrubTimelineTo(scrub);
            }

            ImGui::Separator();
            ImGui::BeginChild("##tl_tracks", ImVec2(0, 0), false);
            ImDrawList *dl = ImGui::GetWindowDrawList();
            const float dur_safe = std::max(0.1f, timeline_duration_);
            engine_->world().each<ECS::MeshComponent>([&](ECS::Entity e, const ECS::MeshComponent &) {
                const auto mat = activeEntityMaterial(*engine_, e);
                if (!mat || !mat->usesSurfaceFx()) return;
                const auto &fx = mat->fx;
                const float width = ImGui::GetContentRegionAvail().x;
                const float label = std::min(256.f, width * .42f);
                ImGui::PushID(int(e.id));
                const std::string name = "FX / " + engine_->world().entityName(e);
                bool selected = selection_ && selection_->containsEntity(engine_->world(), e);
                if (ImGui::Selectable((name + "##surface").c_str(), selected, 0, ImVec2(label - 8.f, 21.f)) && selection_)
                    selection_->selectEntity(engine_->world(), e, false);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s | %s | %.0f%% strength\nSelect to edit the material in the Inspector.",
                                      mat->name.c_str(), mat->usesSurfaceLayer() ? "Layer" : "Standalone",
                                      100.f * fx.sample(timeline_time_));
                ImGui::SameLine(label);
                const auto p = ImGui::GetCursorScreenPos();
                const float w = std::max(1.f, ImGui::GetContentRegionAvail().x - 4.f);
                ImGui::InvisibleButton("##fx_seek", ImVec2(w, 21.f));
                if (ImGui::IsItemActive() && (ImGui::IsItemActivated() || ImGui::GetIO().MouseDelta.x != 0.f))
                {
                    io_playing = false;
                    scrubTimelineTo(dur_safe * std::clamp((ImGui::GetIO().MousePos.x - p.x) / w, 0.f, 1.f));
                }
                dl->AddRectFilled(p, {p.x + w, p.y + 21.f}, Theme::kBgDarkest, 3.f);
                if (ImGui::IsItemVisible())
                {
                    const int samples = fx.curve.empty() ? 1 : std::clamp(int(w / 2), 24, 512);
                    for (int i = 0; i <= samples; ++i)
                    {
                        const float t = float(i) / samples;
                        dl->PathLineTo({p.x + w * t, p.y + 19.f - 17.f * fx.sample(t * dur_safe)});
                    }
                    dl->PathStroke(Theme::kNodeVfx, 0, 1.7f);
                    const float x = p.x + w * std::clamp(timeline_time_ / dur_safe, 0.f, 1.f);
                    dl->AddLine({x, p.y}, {x, p.y + 21.f}, Theme::kAccentBright, 2.f);
                }
                ImGui::PopID();
            });
            engine_->world().each<ECS::ParticleEmitterComponent>([&](ECS::Entity e, ECS::ParticleEmitterComponent &pe) {
                const std::string nm = engine_->world().entityName(e);
                const ImVec2 rpos = ImGui::GetCursorScreenPos();
                const float avail_w = ImGui::GetContentRegionAvail().x;
                const float label_w = 256.0f;
                const float bar_w = std::max(80.0f, avail_w - label_w - 8.0f);

                const bool sel = selection_ && selection_->containsEntity(engine_->world(), e);
                std::string tags;
                if (pe.gpu_simulation) tags += pe.gpu.id && !pe.gpu_failed ? " [GPU]" : " [CPU]";
                if (!pe.sub_emitters.empty()) tags += " [Sub]";
                if (pe.trail_enabled) tags += " [Trl]";
                dl->PushClipRect(rpos, ImVec2(rpos.x + label_w - 8.0f, rpos.y + 20.0f), true);
                if (ImGui::Selectable((nm + " (" + std::to_string(pe.alive_count) + ")" + tags + "##trk_" +
                                       std::to_string(e.id)).c_str(),
                                      sel, 0, ImVec2(label_w - 8.0f, 18.0f)))
                {
                    if (selection_) selection_->selectEntity(engine_->world(), e, false);
                }
                dl->PopClipRect();

                const ImVec2 b0(rpos.x + label_w, rpos.y + 2.0f);
                const ImVec2 b1(b0.x + bar_w, rpos.y + 18.0f);
                dl->AddRectFilled(b0, b1, Theme::kBgDarkest, 3.0f);
                const float start_f = std::clamp(pe.start_delay / dur_safe, 0.0f, 1.0f);
                const float clip_end = pe.duration > 0.0f
                                           ? (pe.looping ? timeline_duration_ : std::min(pe.start_delay + pe.duration, timeline_duration_))
                                           : (pe.one_shot ? std::min(pe.start_delay + pe.lifetime_max, timeline_duration_) : timeline_duration_);
                const float end_f = std::clamp(clip_end / dur_safe, start_f, 1.0f);
                dl->AddRectFilled(ImVec2(b0.x + bar_w * start_f, b0.y),
                                  ImVec2(b0.x + bar_w * end_f, b1.y), IM_COL32(235, 155, 62, 115), 3.0f);
                for (const auto &burst : pe.bursts)
                {
                    const uint32_t max_draw = burst.cycles == 0 ? 8u : std::min(burst.cycles, 8u);
                    for (uint32_t c = 0; c < max_draw; ++c)
                    {
                        const float bt = pe.start_delay + burst.time + (float)c * std::max(0.001f, burst.interval);
                        if (bt > timeline_duration_) break;
                        const float bx = b0.x + bar_w * std::clamp(bt / dur_safe, 0.0f, 1.0f);
                        const float by = (b0.y + b1.y) * 0.5f;
                        dl->AddQuadFilled(ImVec2(bx, by - 4.5f), ImVec2(bx + 4.5f, by),
                                          ImVec2(bx, by + 4.5f), ImVec2(bx - 4.5f, by),
                                          IM_COL32(255, 224, 96, 235));
                    }
                }
                const float playhead_x = b0.x + bar_w * std::clamp(timeline_time_ / dur_safe, 0.0f, 1.0f);
                dl->AddLine(ImVec2(playhead_x, b0.y - 1.0f), ImVec2(playhead_x, b1.y + 1.0f), Theme::kAccentBright, 2.0f);
                dl->AddRect(b0, b1, Theme::kBorder, 3.0f);
            });
            engine_->world().each<ECS::TrailRendererComponent>([&](ECS::Entity e, ECS::TrailRendererComponent &tr) {
                const std::string nm = engine_->world().entityName(e);
                const ImVec2 rpos = ImGui::GetCursorScreenPos();
                const float avail_w = ImGui::GetContentRegionAvail().x;
                const float label_w = 256.0f;
                const float bar_w = std::max(80.0f, avail_w - label_w - 8.0f);
                const bool sel = selection_ && selection_->containsEntity(engine_->world(), e);
                dl->PushClipRect(rpos, ImVec2(rpos.x + label_w - 8.0f, rpos.y + 20.0f), true);
                if (ImGui::Selectable((nm + " [Ribbon:" + std::to_string(tr.points.size()) + "]##trkt_" +
                                       std::to_string(e.id)).c_str(),
                                      sel, 0, ImVec2(label_w - 6.0f, 18.0f)))
                {
                    if (selection_) selection_->selectEntity(engine_->world(), e, false);
                }
                dl->PopClipRect();
                const ImVec2 b0(rpos.x + label_w, rpos.y + 2.0f);
                const ImVec2 b1(b0.x + bar_w, rpos.y + 18.0f);
                dl->AddRectFilled(b0, b1, Theme::kBgDarkest, 3.0f);
                dl->AddRectFilled(b0, b1, IM_COL32(82, 198, 255, 95), 3.0f);
                const float playhead_x = b0.x + bar_w * std::clamp(timeline_time_ / dur_safe, 0.0f, 1.0f);
                dl->AddLine(ImVec2(playhead_x, b0.y - 1.0f), ImVec2(playhead_x, b1.y + 1.0f), Theme::kAccentBright, 2.0f);
                dl->AddRect(b0, b1, Theme::kBorder, 3.0f);
            });
            ImGui::EndChild();
            ImGui::End();
        }

        void BottomPanels::drawDebuggerPanel()
        {
            if (!ImGui::Begin("Debugger"))
            {
                ImGui::End();
                return;
            }
            if (!engine_)
            {
                ImGui::End();
                return;
            }

            const auto &st = engine_->render().stats();
            ImGui::Text("RHI Backend: %s (%s)",
                        RHI::backendTypeName(engine_->device()->backend()),
                        engine_->device()->info().device_name.c_str());
            ImGui::SameLine(0.0f, 24.0f);
            ImGui::Text("FPS: %.1f  (%.2f ms)  |  Draw Calls: %u  |  Triangles: %u  |  Entities: %zu",
                        engine_->fps(), engine_->frameTimeMs(), st.draw_calls, st.triangles,
                        engine_->world().entityCount());

            if (!frame_ms_ring_.empty())
            {
                ImGui::PlotLines("Frame Time (ms)",
                                 frame_ms_ring_.data(),
                                 (int)frame_ms_ring_.size(),
                                 (int)frame_ms_head_,
                                 nullptr, 0.0f, 33.3f, ImVec2(-1.0f, 44.0f));
            }

            ImGui::Separator();
            auto &rs = engine_->render().settings();
            const auto &od = st.overdraw;
            ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "Transparent Overdraw Analyzer");
            ImGui::SameLine();
            ImGui::Checkbox("Heatmap##dbg_od", &rs.transparent_overdraw_view);
            ImGui::SameLine();
            int res_idx = int(rs.transparent_particle_resolution);
            ImGui::SetNextItemWidth(104.0f);
            if (ImGui::Combo("##dbg_res", &res_idx, "Full (1x)\0Half (1/2x)\0Auto\0"))
                rs.transparent_particle_resolution = Render::TransparentResolution(std::clamp(res_idx, 0, 2));
            ImGui::SameLine();
            ImGui::Checkbox("Coalesce##dbg_od", &rs.transparent_batch_coalescing);
            ImGui::SameLine();
            ImGui::Checkbox("Tight##dbg_od", &rs.transparent_tight_billboards);
            ImGui::SameLine();
            ImGui::Checkbox("Alpha Trim##dbg_od", &rs.transparent_alpha_discard);
            ImGui::SameLine();
            ImGui::Checkbox("Transmittance Cull##dbg_od", &rs.transparent_transmittance_cull);
            ImGui::SameLine();
            if (ImGui::SmallButton("Mobile Preset##dbg_od"))
            {
                rs.transparent_particle_resolution = Render::TransparentResolution::Auto;
                rs.transparent_auto_half_res_fill = 1.2f;
                rs.transparent_tight_billboards = true;
                rs.transparent_alpha_discard = true;
                rs.transparent_transmittance_cull = true;
                rs.transparent_max_particle_screen_size = 0.45f;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Reset##dbg_od"))
            {
                const Render::RenderSettings def{};
                rs.transparent_overdraw_view = def.transparent_overdraw_view;
                rs.transparent_batch_coalescing = def.transparent_batch_coalescing;
                rs.transparent_tight_billboards = def.transparent_tight_billboards;
                rs.transparent_alpha_discard = def.transparent_alpha_discard;
                rs.transparent_particle_resolution = def.transparent_particle_resolution;
                rs.transparent_auto_half_res_fill = def.transparent_auto_half_res_fill;
                rs.transparent_transmittance_cull = def.transparent_transmittance_cull;
                rs.transparent_max_particle_screen_size = def.transparent_max_particle_screen_size;
                rs.transparent_overdraw_budget = def.transparent_overdraw_budget;
            }

            const float saved = od.raw_fill_ratio > 1e-4f
                ? std::clamp((1.0f - od.effective_fill_ratio / od.raw_fill_ratio) * 100.0f, 0.0f, 100.0f) : 0.0f;
            const uint32_t culled_total = od.culled_occluded + od.culled_budget + od.culled_near_size +
                                          od.culled_subpixel + od.culled_frustum;
            ImGui::Text("Fill %.2fx -> %.2fx (%.0f%% saved)  |  Peak %u  |  Hot(>4x) %.1f%%  |  Draws %u  |  Depth Splits %u  |  Half-Res %s (%u)  |  Culled %u",
                        od.raw_fill_ratio, od.effective_fill_ratio, saved,
                        od.max_layers, od.hot_tiles_pct, od.transparent_draws, od.depth_pass_splits,
                        od.half_res_active ? "ON" : "OFF", od.half_res_particles, culled_total);

            if (!od.top_contributors.empty() &&
                ImGui::BeginTable("##od_contrib", 7,
                                  ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY,
                                  ImVec2(0.0f, 0.0f)))
            {
                ImGui::TableSetupColumn("Entity", ImGuiTableColumnFlags_WidthStretch, 32.f);
                ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 86.f);
                ImGui::TableSetupColumn("Layers", ImGuiTableColumnFlags_WidthFixed, 54.f);
                ImGui::TableSetupColumn("Raw Fill", ImGuiTableColumnFlags_WidthFixed, 68.f);
                ImGui::TableSetupColumn("Eff Fill", ImGuiTableColumnFlags_WidthFixed, 68.f);
                ImGui::TableSetupColumn("Peak", ImGuiTableColumnFlags_WidthFixed, 48.f);
                ImGui::TableSetupColumn("Cost Flags", ImGuiTableColumnFlags_WidthStretch, 26.f);
                ImGui::TableHeadersRow();
                for (const auto &c : od.top_contributors)
                {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    const ECS::Entity ent = engine_->world().findEntity(c.name);
                    const bool sel = ent.valid() && selection_ && selection_->containsEntity(engine_->world(), ent);
                    char row_lbl[192];
                    std::snprintf(row_lbl, sizeof(row_lbl), "%s##od_%u_%u", c.name.c_str(), c.entity_id, (unsigned)c.kind);
                    if (ImGui::Selectable(row_lbl, sel, ImGuiSelectableFlags_SpanAllColumns) && ent.valid() && selection_)
                        selection_->selectEntity(engine_->world(), ent, false);
                    ImGui::TableNextColumn(); ImGui::TextDisabled("%s", Render::transparentKindName(c.kind));
                    ImGui::TableNextColumn(); ImGui::Text("%u", c.instances);
                    ImGui::TableNextColumn(); ImGui::Text("%.2fx", c.raw_fill_ratio);
                    ImGui::TableNextColumn(); ImGui::Text("%.2fx", c.fill_ratio);
                    ImGui::TableNextColumn(); ImGui::Text("%u", c.max_layers);
                    ImGui::TableNextColumn();
                    std::string flags;
                    if (c.half_res) flags += "Half ";
                    if (c.depth_fade) flags += "Soft ";
                    if (c.distortion) flags += "Warp ";
                    if (c.additive) flags += "Add";
                    if (flags.empty()) flags = "Alpha";
                    ImGui::TextDisabled("%s", flags.c_str());
                }
                ImGui::EndTable();
            }
            ImGui::End();
        }

        void BottomPanels::drawResourcesPanel()
        {
            if (!ImGui::Begin("Resources"))
            {
                ImGui::End();
                return;
            }
            if (!engine_)
            {
                ImGui::End();
                return;
            }

            const Assets::MemoryBudgetSnapshot snap = Assets::collectEngineMemoryBudget(*engine_, 0);
            auto statusColor = [](Assets::BudgetStatus st) -> ImVec4 {
                switch (st)
                {
                case Assets::BudgetStatus::Exceeded: return ImVec4(0.95f, 0.30f, 0.30f, 1.0f);
                case Assets::BudgetStatus::Warning:  return ImVec4(0.95f, 0.72f, 0.22f, 1.0f);
                default:                             return ImVec4(0.28f, 0.78f, 0.48f, 1.0f);
                }
            };
            auto drawBar = [&](const char *label, const Assets::MemoryCategoryStats &c) {
                const float ratio = std::clamp(c.usageRatio(), 0.0f, 1.0f);
                char overlay[160];
                if (c.budget_bytes > 0)
                {
                    std::snprintf(overlay, sizeof(overlay), "%s / %s  (%.0f%%, %zu items, peak %s)",
                                  Assets::formatBytes(c.used_bytes).c_str(),
                                  Assets::formatBytes(c.budget_bytes).c_str(),
                                  c.usageRatio() * 100.0f, c.item_count,
                                  Assets::formatBytes(c.peak_bytes).c_str());
                }
                else
                {
                    std::snprintf(overlay, sizeof(overlay), "%s  (%zu items)",
                                  Assets::formatBytes(c.used_bytes).c_str(), c.item_count);
                }
                ImGui::Text("%-18s", label);
                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_PlotHistogram, statusColor(c.status));
                ImGui::ProgressBar(ratio, ImVec2(-1.0f, 18.0f), overlay);
                ImGui::PopStyleColor();
            };

            const float avail_w = ImGui::GetContentRegionAvail().x;
            ImGui::BeginChild("##res_mem_left", ImVec2(avail_w * 0.54f, 0.0f), true);
            uint64_t cold_bytes = 0;
            size_t cold_count = 0;
            for (const auto &it : snap.top_consumers)
                if (!it.pinned) { cold_bytes += it.bytes; ++cold_count; }
            ImGui::TextColored(statusColor(snap.overall_status), "Memory Budget [%s]",
                               Assets::budgetStatusName(snap.overall_status));
            ImGui::SameLine();
            ImGui::TextDisabled("Cold(evictable): %zu (%s)  |  Evicted: %zu (%s)",
                                cold_count, Assets::formatBytes(cold_bytes).c_str(),
                                snap.cpu_total.evicted_items + snap.gpu_total.evicted_items,
                                Assets::formatBytes(snap.cpu_total.evicted_bytes + snap.gpu_total.evicted_bytes).c_str());

            drawBar("CPU Asset Cache", snap.cpu_total);
            drawBar("GPU Textures", snap.gpu_textures);
            drawBar("GPU Meshes", snap.gpu_meshes);
            drawBar("GPU RenderTargets", snap.gpu_render_targets);
            drawBar("Total GPU", snap.gpu_total);

            if (engine_->hasAssets())
            {
                Assets::MemoryBudgetConfig cfg = engine_->assets().memoryBudget();
                int cpu_mb = (int)(cfg.cpu_asset_cache_bytes / (1024ull * 1024ull));
                int gpu_tex_mb = (int)(cfg.gpu_texture_bytes / (1024ull * 1024ull));
                int gpu_tot_mb = (int)(cfg.total_gpu_bytes / (1024ull * 1024ull));
                bool changed = false;
                ImGui::SetNextItemWidth(76.0f);
                changed |= ImGui::DragInt("CPU MiB", &cpu_mb, 4.0f, 1, 4096);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(76.0f);
                changed |= ImGui::DragInt("GPU Tex MiB", &gpu_tex_mb, 4.0f, 1, 4096);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(76.0f);
                changed |= ImGui::DragInt("GPU Tot MiB", &gpu_tot_mb, 8.0f, 16, 8192);
                ImGui::SameLine();
                changed |= ImGui::Checkbox("Auto-Evict", &cfg.auto_evict);
                if (changed)
                {
                    cfg.cpu_asset_cache_bytes = (uint64_t)std::max(1, cpu_mb) * 1024ull * 1024ull;
                    cfg.gpu_texture_bytes = (uint64_t)std::max(1, gpu_tex_mb) * 1024ull * 1024ull;
                    cfg.total_gpu_bytes = (uint64_t)std::max(16, gpu_tot_mb) * 1024ull * 1024ull;
                    engine_->assets().setMemoryBudget(cfg);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Enforce Budget"))
                {
                    const auto ev = Assets::enforceEngineMemoryBudget(*engine_);
                    if (ev.evicted_items > 0)
                        last_evict_summary_ = "Enforced budget: evicted " + std::to_string(ev.evicted_items) +
                                              " item(s), reclaimed " + Assets::formatBytes(ev.evicted_bytes);
                    else
                        last_evict_summary_ = "Within budget (0 evicted). Lower MiB budget or click 'Purge All Cold'.";
                    addLog(LogSeverity::Info, "[Resources] " + last_evict_summary_);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Purge All Cold"))
                {
                    const auto ev = Assets::purgeEngineColdCaches(*engine_);
                    last_evict_summary_ = "Purged " + std::to_string(ev.evicted_items) + " cold item(s), reclaimed " +
                                          Assets::formatBytes(ev.evicted_bytes);
                    addLog(LogSeverity::Info, "[Resources] " + last_evict_summary_);
                }
                if (!last_evict_summary_.empty())
                    ImGui::TextDisabled("%s", last_evict_summary_.c_str());
            }

            if (!snap.top_consumers.empty() &&
                ImGui::BeginTable("##top_res_table", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY, ImVec2(0, 0)))
            {
                ImGui::TableSetupColumn("Resource", ImGuiTableColumnFlags_WidthStretch, 46.0f);
                ImGui::TableSetupColumn("Category", ImGuiTableColumnFlags_WidthStretch, 22.0f);
                ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthStretch, 18.0f);
                ImGui::TableSetupColumn("State", ImGuiTableColumnFlags_WidthStretch, 14.0f);
                ImGui::TableHeadersRow();
                const size_t show_rows = std::min<size_t>(snap.top_consumers.size(), 24);
                for (size_t ri = 0; ri < show_rows; ++ri)
                {
                    const auto &it = snap.top_consumers[ri];
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn(); ImGui::TextUnformatted(it.key.c_str());
                    ImGui::TableNextColumn(); ImGui::TextDisabled("%s", it.category.c_str());
                    ImGui::TableNextColumn(); ImGui::TextUnformatted(Assets::formatBytes(it.bytes).c_str());
                    ImGui::TableNextColumn();
                    if (it.pinned)
                        ImGui::TextDisabled("Pinned");
                    else
                        ImGui::TextColored(ImVec4(0.35f, 0.85f, 1.0f, 1.0f), "Cold");
                }
                ImGui::EndTable();
            }
            ImGui::EndChild();

            ImGui::SameLine();
            ImGui::BeginChild("##res_closure_right", ImVec2(0.0f, 0.0f), true);
            if (ImGui::SmallButton("Audit Live Scene Closure"))
            {
                scene_closure_ = Assets::computeLiveSceneClosure(*engine_, "live_scene");
                has_scene_closure_ = true;
            }
            ImGui::SameLine();
            if (engine_->hasAssets() && ImGui::SmallButton("Find Unused Assets"))
            {
                unused_audit_ = engine_->assets().findUnusedAssets();
                has_unused_audit_ = true;
            }
            if (!has_scene_closure_)
            {
                scene_closure_ = Assets::computeLiveSceneClosure(*engine_, "live_scene");
                has_scene_closure_ = true;
            }
            ImGui::Text("Scene Closure: %zu assets  |  %zu edges  |  %s",
                        scene_closure_.nodes.size(), scene_closure_.edges.size(),
                        scene_closure_.complete ? "COMPLETE" : "INCOMPLETE");
            ImGui::TextDisabled("Disk: %s  |  Est. CPU: %s  |  Est. GPU: %s",
                                Assets::formatBytes(scene_closure_.total_disk_bytes).c_str(),
                                Assets::formatBytes(scene_closure_.total_estimated_cpu_bytes).c_str(),
                                Assets::formatBytes(scene_closure_.total_estimated_gpu_bytes).c_str());
            if (!scene_closure_.missing.empty())
            {
                ImGui::TextColored(ImVec4(0.95f, 0.35f, 0.35f, 1.0f),
                                   "Missing (%zu):", scene_closure_.missing.size());
                for (const auto &m : scene_closure_.missing)
                    ImGui::BulletText("[%s] %s <- %s", m.role.c_str(), m.raw_ref.c_str(), m.from_path.c_str());
            }
            if (!scene_closure_.cycles.empty())
            {
                ImGui::TextColored(ImVec4(0.95f, 0.65f, 0.25f, 1.0f),
                                   "Cycles (%zu):", scene_closure_.cycles.size());
                for (const auto &cyc : scene_closure_.cycles)
                {
                    std::string s;
                    for (size_t i = 0; i < cyc.size(); ++i) s += (i ? " -> " : "") + cyc[i];
                    ImGui::BulletText("%s", s.c_str());
                }
            }
            for (const auto &cat : scene_closure_.categories)
            {
                ImGui::BulletText("%s: %zu files  |  Disk %s  |  CPU %s  |  GPU %s",
                                  cat.category.c_str(), cat.count,
                                  Assets::formatBytes(cat.disk_bytes).c_str(),
                                  Assets::formatBytes(cat.estimated_cpu_bytes).c_str(),
                                  Assets::formatBytes(cat.estimated_gpu_bytes).c_str());
            }
            if (has_unused_audit_)
            {
                ImGui::Separator();
                ImGui::Text("Unused Assets: %zu / %zu  (Reclaimable: %s)",
                            unused_audit_.unused_virtual_paths.size(), unused_audit_.total_indexed_assets,
                            Assets::formatBytes(unused_audit_.reclaimable_disk_bytes).c_str());
                const size_t show = std::min<size_t>(unused_audit_.unused_virtual_paths.size(), 12);
                for (size_t i = 0; i < show; ++i)
                    ImGui::BulletText("%s", unused_audit_.unused_virtual_paths[i].c_str());
                if (unused_audit_.unused_virtual_paths.size() > show)
                    ImGui::TextDisabled("... +%zu more", unused_audit_.unused_virtual_paths.size() - show);
            }
            ImGui::EndChild();
            ImGui::End();
        }

        void BottomPanels::startExternal3DAssetJob(const std::string &prompt, bool auto_rig, bool replace_selected)
        {
            if (prompt.empty() || ext3d_busy_.load() || ai_gen_.isBusy()) return;
            if (ext3d_worker_.joinable()) ext3d_worker_.join();

            std::string slug;
            for (unsigned char c : prompt)
            {
                if (std::isalnum(c)) slug.push_back((char)std::tolower(c));
                else if ((c == ' ' || c == '-' || c == '_') && !slug.empty() && slug.back() != '_')
                    slug.push_back('_');
                if (slug.size() >= 24) break;
            }
            while (!slug.empty() && slug.back() == '_') slug.pop_back();
            if (slug.empty()) slug = "ai_asset";

            const auto us = (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count() %
                            100000000ull;
            char fname[96];
            std::snprintf(fname, sizeof(fname), "%s_%08llu.glb", slug.c_str(), (unsigned long long)us);
            const std::string rel = std::string("models/ai_generated/") + fname;
            const std::string abs = ResourceIO::joinPath(asset_root_, rel);
            const std::string node_name = "AI_" + slug;
            const int max_cr = std::max(10, ai_ext3d_max_credits_);

            {
                std::lock_guard<std::mutex> lock(ext3d_mutex_);
                ext3d_progress_ = auto_rig ? "Starting External 3D + Auto-Rig..." : "Starting External 3D Asset generation...";
                ext3d_rel_path_ = rel;
                ext3d_node_name_ = node_name;
                ext3d_replace_sel_ = replace_selected;
            }
            ext3d_done_.store(false);
            ext3d_busy_.store(true);
            ai_status_msg_ = "Generating 3D GLB asset...";

            ext3d_worker_ = std::thread([this, prompt, abs, auto_rig, max_cr]() {
                AI::External3DProvider prov;
                AI::External3DRequest req;
                req.prompt = prompt;
                req.out_glb_path = abs;
                req.face_limit = auto_rig ? 24000 : 40000;
                req.max_credits = max_cr;
                req.auto_rig = auto_rig;
                AI::External3DResult res = prov.generate3DModel(req, [this](int /*pct*/, const std::string &stage) {
                    std::lock_guard<std::mutex> lock(ext3d_mutex_);
                    ext3d_progress_ = stage;
                });
                {
                    std::lock_guard<std::mutex> lock(ext3d_mutex_);
                    ext3d_result_ = std::move(res);
                }
                ext3d_done_.store(true);
                ext3d_busy_.store(false);
            });
        }

        void BottomPanels::drawAiCopilotPanel()
        {
            if (!ImGui::Begin("AI Copilot"))
            {
                ImGui::End();
                return;
            }
            if (!ai_ext3d_inited_)
            {
                ai_ext3d_inited_ = true;
                ai_use_external_3d_ = AI::External3DProvider::isConfigured();
            }

            const bool has_ext3d = AI::External3DProvider::isConfigured();
            const bool busy = ai_gen_.isBusy() || ext3d_busy_.load();

            Theme::drawIcon(ImGui::GetWindowDrawList(), EditorIcon::Sparkles,
                            ImVec2(ImGui::GetCursorScreenPos().x + 9.0f, ImGui::GetCursorScreenPos().y + 9.0f),
                            15.0f, Theme::kAccentBright);
            ImGui::Dummy(ImVec2(20.0f, 18.0f));
            ImGui::SameLine();
            ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "Genesis AI Copilot");
            ImGui::SameLine();
            if (has_ext3d)
                ImGui::TextColored(ImVec4(0.32f, 0.94f, 0.65f, 1.0f), "[External 3D Ready]");
            else
                ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.30f, 1.0f), "[3D Provider: Unconfigured]");
            ImGui::SameLine();
            if (ImGui::SmallButton("Check Quota"))
            {
                AI::External3DProvider prov;
                std::string qerr;
                if (prov.getQuota(ai_ext3d_quota_, &qerr))
                    ai_status_msg_ = "3D Provider Quota: " + std::to_string(ai_ext3d_quota_) + " credits";
                else
                    ai_status_msg_ = "Quota check: " + qerr;
            }
            if (ai_ext3d_quota_ >= 0)
            {
                ImGui::SameLine();
                ImGui::TextDisabled("(%d cr)", ai_ext3d_quota_);
            }

            ImGui::Checkbox("Refine Current Scene", &ai_refine_current_);
            ImGui::SameLine();
            ImGui::Checkbox("External 3D Hero", &ai_use_external_3d_);
            ImGui::SameLine();
            ImGui::Checkbox("Auto-Rig + Anims", &ai_auto_rig_3d_);
            ImGui::SameLine();
            ImGui::Checkbox("Replace Selected", &ai_replace_selected_);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(68.0f);
            ImGui::InputInt("MaxCr", &ai_ext3d_max_credits_, 0, 0);
            if (ai_ext3d_max_credits_ < 10) ai_ext3d_max_credits_ = 10;

            ImGui::SetNextItemWidth(std::max(160.0f, ImGui::GetContentRegionAvail().x - 312.0f));
            ImGui::InputTextWithHint("##ai_prompt", "Describe a 3D scene or standalone 3D prop/character...",
                                     ai_prompt_buf_, sizeof(ai_prompt_buf_));
            ImGui::SameLine();
            ImGui::BeginDisabled(busy);
            if (ImGui::Button(ai_gen_.isBusy() ? "Synthesizing..." : "Generate Scene", ImVec2(140.0f, 0.0f)))
            {
                AI::SceneGenerationRequest req;
                req.prompt = ai_prompt_buf_;
                req.asset_root = asset_root_;
                req.mode = AI::GenerationBackendMode::Auto; // Remote LLM if configured, otherwise local semantic synthesizer!
                req.generate_external_hero = ai_use_external_3d_;
                req.external_3d_max_credits = ai_ext3d_max_credits_;
                if (ai_refine_current_ && engine_)
                    req.existing_scene_json = SceneIoBridge::serializeSceneToText(*engine_, "CurrentScene", asset_root_);
                ai_status_msg_ = "Generating scene...";
                ai_gen_.startAsync(req);
            }
            ImGui::SameLine();
            if (ImGui::Button(ext3d_busy_.load() ? "Generating 3D..." : "Generate 3D Asset", ImVec2(156.0f, 0.0f)))
            {
                startExternal3DAssetJob(ai_prompt_buf_, ai_auto_rig_3d_, ai_replace_selected_);
            }
            ImGui::EndDisabled();

            if (busy)
            {
                std::string pmsg;
                if (ext3d_busy_.load())
                {
                    std::lock_guard<std::mutex> lock(ext3d_mutex_);
                    pmsg = ext3d_progress_;
                }
                else
                {
                    pmsg = ai_gen_.progressMessage();
                }
                const char spin[] = "|/-\\";
                ImGui::TextColored(ImVec4(1.0f, 0.86f, 0.35f, 1.0f), "[%c] %s",
                                   spin[(int)(ImGui::GetTime() * 8.0) & 3],
                                   pmsg.empty() ? "Working..." : pmsg.c_str());
            }
            else if (!ai_status_msg_.empty())
                ImGui::TextDisabled("Status: %s", ai_status_msg_.c_str());
            else
                ImGui::TextDisabled("Uses configured OpenAI/Responses LLM when available, with deterministic local semantic fallback.");

            ImGui::End();
        }

    } // namespace Editor
} // namespace Genesis
