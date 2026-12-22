/*
 * Genesis Render Editor - Visual Animation State Machine, BlendSpace & Event Timeline Editor (P4-2)
 */
#include "editor/ui/animation_editor.hpp"

#include "animation/animation_io.hpp"
#include "animation/animation_system.hpp"
#include "animation/skeleton.hpp"
#include "editor/core/component_registry.hpp"
#include "editor/core/editor_meta.hpp"
#include "editor/ui/editor_theme.hpp"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <unordered_set>
#include <vector>

namespace Genesis
{
    namespace Editor
    {
        namespace
        {
            using namespace Animation;

            struct DiscoveredBlendNode
            {
                std::string label;
                std::shared_ptr<AnimationNode> node;
            };

            void collectBlendNodes(const std::shared_ptr<AnimationNode> &node,
                                   const std::string &prefix,
                                   std::vector<DiscoveredBlendNode> &out,
                                   int depth = 0)
            {
                if (!node || depth > 12) return;
                if (auto bs1 = std::dynamic_pointer_cast<BlendSpace1DNode>(node))
                {
                    out.push_back({prefix + "BlendSpace 1D (" + (bs1->parameter.empty() ? "pos" : bs1->parameter) + ")", node});
                    return;
                }
                if (auto bs2 = std::dynamic_pointer_cast<BlendSpace2DNode>(node))
                {
                    out.push_back({prefix + "BlendSpace 2D (" +
                                   (bs2->parameter_x.empty() ? "x" : bs2->parameter_x) + "," +
                                   (bs2->parameter_y.empty() ? "y" : bs2->parameter_y) + ")", node});
                    return;
                }
                if (auto b2 = std::dynamic_pointer_cast<Blend2Node>(node))
                {
                    out.push_back({prefix + "Blend2" + (b2->filter_enabled ? " [Masked]" : ""), node});
                    collectBlendNodes(b2->a, prefix + "A/", out, depth + 1);
                    collectBlendNodes(b2->b, prefix + "B/", out, depth + 1);
                    return;
                }
                if (auto a2 = std::dynamic_pointer_cast<Add2Node>(node))
                {
                    out.push_back({prefix + "Add2" + (a2->filter_enabled ? " [Masked]" : ""), node});
                    collectBlendNodes(a2->base, prefix + "Base/", out, depth + 1);
                    collectBlendNodes(a2->additive, prefix + "Add/", out, depth + 1);
                    return;
                }
                if (auto sm = std::dynamic_pointer_cast<StateMachineNode>(node))
                {
                    for (const auto &st : sm->machine.states)
                        if (st.motion) collectBlendNodes(st.motion, prefix + "State '" + st.name + "': ", out, depth + 1);
                }
            }

            std::string pickClip(const std::vector<std::string> &clips,
                                 const std::vector<const char *> &preferred,
                                 const std::string &fallback)
            {
                for (const char *want : preferred)
                    for (const auto &c : clips)
                        if (c == want) return c;
                return clips.empty() ? fallback : clips.front();
            }

            std::string stateKindTag(const AnimationState &st)
            {
                if (!st.motion) return "[Clip]";
                if (dynamic_cast<BlendSpace1DNode *>(st.motion.get())) return "[BS1D]";
                if (dynamic_cast<BlendSpace2DNode *>(st.motion.get())) return "[BS2D]";
                if (dynamic_cast<Add2Node *>(st.motion.get())) return "[Add2]";
                if (dynamic_cast<Blend2Node *>(st.motion.get())) return "[Blend2]";
                return "[Node]";
            }

            std::string stateSubtitle(const AnimationState &st)
            {
                if (!st.motion) return st.clip.empty() ? "(none)" : st.clip;
                if (auto *bs1 = dynamic_cast<BlendSpace1DNode *>(st.motion.get()))
                    return "param: " + (bs1->parameter.empty() ? "position" : bs1->parameter);
                if (auto *bs2 = dynamic_cast<BlendSpace2DNode *>(st.motion.get()))
                    return (bs2->parameter_x.empty() ? "x" : bs2->parameter_x) + "/" +
                           (bs2->parameter_y.empty() ? "y" : bs2->parameter_y);
                return "sub-graph";
            }

            void autoLayoutStates(AnimationStateMachine &sm)
            {
                const size_t n = sm.states.size();
                if (n == 0) return;
                const float start_x = 22.0f;
                const float start_y = 10.0f;
                const float col_step = 220.0f;
                const float row_step = 56.0f;
                const size_t cols = std::max<size_t>(1, std::min<size_t>(3, n));
                for (size_t i = 0; i < n; ++i)
                {
                    const size_t col = i % cols;
                    const size_t row = i / cols;
                    sm.states[i].editor_pos = Math::Vec2(start_x + (float)col * col_step,
                                                         start_y + (float)row * row_step);
                    sm.states[i].has_editor_pos = true;
                }
            }

            void ensureStatePositions(AnimationStateMachine &sm)
            {
                bool any_missing = false;
                for (const auto &st : sm.states)
                    if (!st.has_editor_pos) { any_missing = true; break; }
                if (any_missing) autoLayoutStates(sm);
            }

            float distPointToSegment(ImVec2 p, ImVec2 a, ImVec2 b)
            {
                const float vx = b.x - a.x, vy = b.y - a.y;
                const float wx = p.x - a.x, wy = p.y - a.y;
                const float c1 = vx * wx + vy * wy;
                if (c1 <= 0.0f) return std::hypot(p.x - a.x, p.y - a.y);
                const float c2 = vx * vx + vy * vy;
                if (c2 <= c1) return std::hypot(p.x - b.x, p.y - b.y);
                const float t = c1 / std::max(1e-6f, c2);
                const float px = a.x + t * vx, py = a.y + t * vy;
                return std::hypot(p.x - px, p.y - py);
            }

            std::vector<int32_t> defaultUpperBodyMask(const ECS::SkeletonComponent *sk)
            {
                std::vector<int32_t> mask;
                if (sk && sk->model)
                {
                    for (size_t i = 0; i < sk->model->nodes.size(); ++i)
                    {
                        std::string n = sk->model->nodes[i].name;
                        for (char &c : n) c = (char)std::tolower((unsigned char)c);
                        if (n.find("spine") != std::string::npos || n.find("chest") != std::string::npos ||
                            n.find("head") != std::string::npos || n.find("neck") != std::string::npos ||
                            n.find("arm") != std::string::npos || n.find("hand") != std::string::npos ||
                            n.find("shoulder") != std::string::npos)
                            mask.push_back((int32_t)i);
                    }
                }
                if (mask.empty()) mask = {2, 3, 4, 5, 6, 7, 8, 9};
                return mask;
            }

            std::vector<int32_t> defaultLowerBodyMask(const ECS::SkeletonComponent *sk)
            {
                std::vector<int32_t> mask;
                if (sk && sk->model)
                {
                    for (size_t i = 0; i < sk->model->nodes.size(); ++i)
                    {
                        std::string n = sk->model->nodes[i].name;
                        for (char &c : n) c = (char)std::tolower((unsigned char)c);
                        if (n.find("root") != std::string::npos || n.find("pelvis") != std::string::npos ||
                            n.find("hip") != std::string::npos || n.find("leg") != std::string::npos ||
                            n.find("foot") != std::string::npos || n.find("toe") != std::string::npos)
                            mask.push_back((int32_t)i);
                    }
                }
                if (mask.empty()) mask = {0, 1, 10, 11, 12, 13, 14, 15};
                return mask;
            }

            std::vector<int32_t> defaultArmsMask(const ECS::SkeletonComponent *sk)
            {
                std::vector<int32_t> mask;
                if (sk && sk->model)
                {
                    for (size_t i = 0; i < sk->model->nodes.size(); ++i)
                    {
                        std::string n = sk->model->nodes[i].name;
                        for (char &c : n) c = (char)std::tolower((unsigned char)c);
                        if (n.find("arm") != std::string::npos || n.find("hand") != std::string::npos ||
                            n.find("shoulder") != std::string::npos)
                            mask.push_back((int32_t)i);
                    }
                }
                if (mask.empty()) mask = {4, 5, 6, 7, 8, 9};
                return mask;
            }

            void bindTreeToPlayer(ECS::World &world, ECS::Entity entity, ECS::AnimationTreeComponent &at)
            {
                if (auto *ap = world.getComponent<ECS::AnimationPlayerComponent>(entity); ap && ap->library)
                {
                    at.tree.setLibrary(ap->library.get());
                    ap->synced_clip_events_revision = 0;
                    if (auto *sm = findStateMachine(at.tree.root))
                    {
                        if (!at.tree.initial_state.empty()) sm->start(at.tree.initial_state, *ap->library);
                        else if (!sm->states.empty()) sm->start(sm->states.front().name, *ap->library);
                    }
                }
            }
        } // namespace

        void AnimationEditor::initialize(Engine *engine, SelectionManager *selection, UndoRedoManager *undo_redo)
        {
            engine_ = engine;
            selection_ = selection;
            undo_redo_ = undo_redo;
        }

        void AnimationEditor::applyLocomotionPreset(Engine &engine, ECS::Entity entity, bool with_upper_body_layer)
        {
            ECS::World &world = engine.world();
            if (!entity.valid() || !world.isAlive(entity)) return;
            if (engine.hasAnimation() && !world.hasComponent<ECS::AnimationPlayerComponent>(entity))
                engine.animation().setupModel(world, entity);
            auto *ap = world.getComponent<ECS::AnimationPlayerComponent>(entity);
            const auto *sk = world.getComponent<ECS::SkeletonComponent>(entity);
            std::vector<std::string> clips = (ap && ap->library) ? ap->library->names() : std::vector<std::string>{};
            const std::string c_idle = pickClip(clips, {"Idle"}, "Idle");
            const std::string c_walk = pickClip(clips, {"Walk"}, c_idle);
            const std::string c_run = pickClip(clips, {"Run", "Walk"}, c_walk);
            const std::string c_wave = pickClip(clips, {"Wave", "Idle"}, c_idle);
            const std::string c_death = pickClip(clips, {"Death", "Idle"}, c_idle);

            auto bs1 = std::make_shared<BlendSpace1DNode>();
            bs1->parameter = "speed";
            auto n_idle = std::make_shared<ClipNode>(); n_idle->clip = c_idle;
            auto n_walk = std::make_shared<ClipNode>(); n_walk->clip = c_walk;
            auto n_run = std::make_shared<ClipNode>(); n_run->clip = c_run;
            bs1->addPoint(0.0f, n_idle);
            bs1->addPoint(0.5f, n_walk);
            bs1->addPoint(1.0f, n_run);

            auto sm = std::make_shared<StateMachineNode>();
            AnimationState s_loco{"Locomotion", c_idle, 1.0f, bs1, Math::Vec2(22.0f, 10.0f), true};
            AnimationState s_wave{"Wave", c_wave, 1.0f, nullptr, Math::Vec2(268.0f, 6.0f), true};
            AnimationState s_death{"Death", c_death, 1.0f, nullptr, Math::Vec2(268.0f, 60.0f), true};
            sm->machine.states = {s_loco, s_wave, s_death};
            sm->machine.transitions = {
                {"Locomotion", "Wave", TransitionMode::Immediate, AdvanceMode::Auto, 0.22f, 1, true, "wave"},
                {"Wave", "Locomotion", TransitionMode::AtEnd, AdvanceMode::Auto, 0.25f, 1, true, ""},
                {"Wave", "Locomotion", TransitionMode::Immediate, AdvanceMode::Auto, 0.2f, 2, true, "speed >= 0.7"},
                {"*", "Death", TransitionMode::Immediate, AdvanceMode::Auto, 0.25f, 0, true, "dead"},
                {"Death", "Locomotion", TransitionMode::Immediate, AdvanceMode::Auto, 0.3f, 1, true, "!dead"},
            };

            auto *at = world.getComponent<ECS::AnimationTreeComponent>(entity);
            if (!at) at = &world.addComponent<ECS::AnimationTreeComponent>(entity);
            at->enabled = true;
            at->tree.active = true;
            at->tree.initial_state = "Locomotion";
            at->tree.setParameter("speed", 0.35f);
            at->tree.setBool("dead", false);
            if (with_upper_body_layer)
            {
                auto layer = std::make_shared<Blend2Node>();
                layer->a = sm;
                auto wave_overlay = std::make_shared<ClipNode>();
                wave_overlay->clip = c_wave;
                layer->b = wave_overlay;
                layer->weight = 0.0f;
                layer->weight_parameter = "upper_wave";
                layer->filter_enabled = true;
                layer->bone_mask = defaultUpperBodyMask(sk);
                at->tree.setParameter("upper_wave", 0.0f);
                at->tree.root = layer;
            }
            else
            {
                at->tree.root = sm;
            }
            // Add default gameplay events onto Walk, Run and Wave clips
            at->tree.setClipEvents(c_walk, {
                {0.22f, "footstep", std::string("left"), 12},
                {0.68f, "footstep", std::string("right"), 15},
            });
            if (c_run != c_walk)
            {
                at->tree.setClipEvents(c_run, {
                    {0.15f, "footstep", std::string("sprint_l"), 12},
                    {0.48f, "footstep", std::string("sprint_r"), 15},
                });
            }
            at->tree.setClipEvents(c_wave, {
                {0.45f, "wave_peak", 1.0f, 9},
            });
            bindTreeToPlayer(world, entity, *at);
        }

        void AnimationEditor::applyBlendSpace1DPreset(Engine &engine, ECS::Entity entity)
        {
            ECS::World &world = engine.world();
            if (!entity.valid() || !world.isAlive(entity)) return;
            if (engine.hasAnimation() && !world.hasComponent<ECS::AnimationPlayerComponent>(entity))
                engine.animation().setupModel(world, entity);
            auto *ap = world.getComponent<ECS::AnimationPlayerComponent>(entity);
            std::vector<std::string> clips = (ap && ap->library) ? ap->library->names() : std::vector<std::string>{};
            const std::string c_idle = pickClip(clips, {"Idle"}, "Idle");
            const std::string c_walk = pickClip(clips, {"Walk"}, c_idle);
            const std::string c_run = pickClip(clips, {"Run", "Walk"}, c_walk);

            auto bs = std::make_shared<BlendSpace1DNode>();
            bs->parameter = "speed";
            auto n0 = std::make_shared<ClipNode>(); n0->clip = c_idle;
            auto n1 = std::make_shared<ClipNode>(); n1->clip = c_walk;
            auto n2 = std::make_shared<ClipNode>(); n2->clip = c_run;
            bs->addPoint(0.0f, n0);
            bs->addPoint(0.5f, n1);
            bs->addPoint(1.0f, n2);

            auto *at = world.getComponent<ECS::AnimationTreeComponent>(entity);
            if (!at) at = &world.addComponent<ECS::AnimationTreeComponent>(entity);
            at->enabled = true;
            at->tree.active = true;
            at->tree.root = bs;
            at->tree.setParameter("speed", 0.5f);
            bindTreeToPlayer(world, entity, *at);
        }

        void AnimationEditor::applyBlendSpace2DPreset(Engine &engine, ECS::Entity entity)
        {
            ECS::World &world = engine.world();
            if (!entity.valid() || !world.isAlive(entity)) return;
            if (engine.hasAnimation() && !world.hasComponent<ECS::AnimationPlayerComponent>(entity))
                engine.animation().setupModel(world, entity);
            auto *ap = world.getComponent<ECS::AnimationPlayerComponent>(entity);
            std::vector<std::string> clips = (ap && ap->library) ? ap->library->names() : std::vector<std::string>{};
            const std::string c_idle = pickClip(clips, {"Idle"}, "Idle");
            const std::string c_walk = pickClip(clips, {"Walk"}, c_idle);
            const std::string c_run = pickClip(clips, {"Run", "Walk"}, c_walk);
            const std::string c_wave = pickClip(clips, {"Wave", "Idle"}, c_idle);

            auto bs2 = std::make_shared<BlendSpace2DNode>();
            bs2->parameter_x = "move_x";
            bs2->parameter_y = "move_y";
            auto n_idle = std::make_shared<ClipNode>(); n_idle->clip = c_idle;
            auto n_walk = std::make_shared<ClipNode>(); n_walk->clip = c_walk;
            auto n_run = std::make_shared<ClipNode>(); n_run->clip = c_run;
            auto n_wave = std::make_shared<ClipNode>(); n_wave->clip = c_wave;
            auto n_strafe = std::make_shared<ClipNode>(); n_strafe->clip = c_walk; n_strafe->speed = 0.85f;
            bs2->addPoint(Math::Vec2(0.0f, 0.0f), n_idle);
            bs2->addPoint(Math::Vec2(0.0f, 0.55f), n_walk);
            bs2->addPoint(Math::Vec2(0.0f, 1.0f), n_run);
            bs2->addPoint(Math::Vec2(1.0f, 0.0f), n_wave);
            bs2->addPoint(Math::Vec2(-1.0f, 0.0f), n_strafe);

            auto *at = world.getComponent<ECS::AnimationTreeComponent>(entity);
            if (!at) at = &world.addComponent<ECS::AnimationTreeComponent>(entity);
            at->enabled = true;
            at->tree.active = true;
            at->tree.root = bs2;
            at->tree.setParameter("move_x", 0.25f);
            at->tree.setParameter("move_y", 0.55f);
            bindTreeToPlayer(world, entity, *at);
        }

        ECS::Entity AnimationEditor::resolveTargetEntity()
        {
            if (!engine_) return ECS::nullEntity();
            ECS::World &world = engine_->world();
            if (selection_ && !selection_->empty())
            {
                ECS::Entity sel = selection_->primaryEntity(world);
                if (sel.valid() && (world.hasComponent<ECS::AnimationTreeComponent>(sel) ||
                                    world.hasComponent<ECS::AnimationPlayerComponent>(sel)))
                {
                    pinned_entity_uid_ = uidOf(world, sel);
                    return sel;
                }
            }
            if (pinned_entity_uid_ != 0)
            {
                ECS::Entity pinned = findEntityByUid(world, pinned_entity_uid_);
                if (pinned.valid() && (world.hasComponent<ECS::AnimationTreeComponent>(pinned) ||
                                       world.hasComponent<ECS::AnimationPlayerComponent>(pinned)))
                    return pinned;
            }
            ECS::Entity first = ECS::nullEntity();
            world.each<ECS::AnimationTreeComponent>([&](ECS::Entity e, ECS::AnimationTreeComponent &) {
                if (!first.valid()) first = e;
            });
            if (!first.valid())
            {
                world.each<ECS::AnimationPlayerComponent>([&](ECS::Entity e, ECS::AnimationPlayerComponent &) {
                    if (!first.valid()) first = e;
                });
            }
            if (first.valid()) pinned_entity_uid_ = uidOf(world, first);
            return first;
        }

        std::string AnimationEditor::captureTreeJson(ECS::Entity entity) const
        {
            if (!engine_ || !entity.valid()) return {};
            const auto *desc = findComponentDescriptor("animation_tree");
            if (!desc || !desc->has(*engine_, entity)) return {};
            return desc->capture_json(*engine_, entity).dump();
        }

        void AnimationEditor::pushTreeUndo(ECS::Entity entity, const std::string &label, const std::string &before_json)
        {
            if (!engine_ || !undo_redo_ || !entity.valid() || before_json.empty()) return;
            const std::string after_json = captureTreeJson(entity);
            if (after_json.empty() || before_json == after_json) return;
            const uint64_t uid = uidOf(engine_->world(), entity);
            Engine *eng = engine_;
            undo_redo_->push(label,
                [eng, uid, before_json]() {
                    ECS::Entity e = findEntityByUid(eng->world(), uid);
                    if (!e.valid()) return;
                    if (const auto *d = findComponentDescriptor("animation_tree"))
                    {
                        try { d->restore_json(*eng, e, nlohmann::json::parse(before_json)); }
                        catch (...) {}
                    }
                },
                [eng, uid, after_json]() {
                    ECS::Entity e = findEntityByUid(eng->world(), uid);
                    if (!e.valid()) return;
                    if (const auto *d = findComponentDescriptor("animation_tree"))
                    {
                        try { d->restore_json(*eng, e, nlohmann::json::parse(after_json)); }
                        catch (...) {}
                    }
                });
        }

        void AnimationEditor::draw(bool &io_simulation_playing, std::function<void()> on_restart_sim)
        {
            if (!ImGui::Begin("Animation Editor"))
            {
                ImGui::End();
                return;
            }
            if (!engine_)
            {
                ImGui::End();
                return;
            }

            ECS::World &world = engine_->world();
            std::vector<ECS::Entity> animated;
            world.each<ECS::AnimationPlayerComponent>([&](ECS::Entity e, ECS::AnimationPlayerComponent &) {
                animated.push_back(e);
            });
            world.each<ECS::AnimationTreeComponent>([&](ECS::Entity e, ECS::AnimationTreeComponent &) {
                if (std::find(animated.begin(), animated.end(), e) == animated.end())
                    animated.push_back(e);
            });

            ECS::Entity target = resolveTargetEntity();

            // ---- Top Toolbar ------------------------------------------------
            ImGui::SetNextItemWidth(170.0f);
            const std::string cur_label = target.valid() ? world.entityName(target) : "(No Animated Character)";
            if (ImGui::BeginCombo("##anim_target", cur_label.c_str()))
            {
                for (ECS::Entity e : animated)
                {
                    const bool is_sel = (e == target);
                    const std::string nm = world.entityName(e) + "##ae_" + std::to_string(e.id);
                    if (ImGui::Selectable(nm.c_str(), is_sel))
                    {
                        target = e;
                        pinned_entity_uid_ = uidOf(world, e);
                        selected_state_idx_ = -1;
                        selected_trans_idx_ = -1;
                        if (selection_) selection_->selectEntity(world, e, false);
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            if (Theme::iconToolbarButton("##anim_play",
                                         io_simulation_playing ? EditorIcon::Pause : EditorIcon::Play,
                                         io_simulation_playing,
                                         io_simulation_playing ? "Pause Animation Preview" : "Play Animation Preview"))
            {
                io_simulation_playing = !io_simulation_playing;
            }
            ImGui::SameLine();
            if (Theme::iconToolbarButton("##anim_restart", EditorIcon::Restart, false, "Reset Animation"))
            {
                if (on_restart_sim) on_restart_sim();
                if (target.valid())
                {
                    if (auto *at = world.getComponent<ECS::AnimationTreeComponent>(target))
                        bindTreeToPlayer(world, target, *at);
                    else if (auto *ap = world.getComponent<ECS::AnimationPlayerComponent>(target); ap && !ap->initial_clip.empty())
                        ap->player.play(ap->initial_clip);
                }
            }

            if (!target.valid())
            {
                ImGui::Separator();
                ImGui::TextDisabled("Select an entity with a rigged model (AnimationPlayer / AnimationTree),");
                ImGui::TextDisabled("or choose Scene -> Load Template: Animation State Machine Showcase (P4-2).");
                ImGui::End();
                return;
            }

            auto *ap = world.getComponent<ECS::AnimationPlayerComponent>(target);
            auto *at = world.getComponent<ECS::AnimationTreeComponent>(target);

            ImGui::SameLine();
            if (!at)
            {
                if (ImGui::Button("+ Add AnimationTree"))
                {
                    applyLocomotionPreset(*engine_, target, true);
                    at = world.getComponent<ECS::AnimationTreeComponent>(target);
                }
            }
            else
            {
                if (ImGui::Button("Presets")) ImGui::OpenPopup("##anim_presets_popup");
                if (ImGui::BeginPopup("##anim_presets_popup"))
                {
                    if (ImGui::MenuItem("Locomotion StateMachine + Upper-Body Layer"))
                    {
                        const std::string before = captureTreeJson(target);
                        applyLocomotionPreset(*engine_, target, true);
                        pushTreeUndo(target, "Apply Locomotion SM Preset", before);
                        selected_state_idx_ = -1; selected_trans_idx_ = -1;
                    }
                    if (ImGui::MenuItem("Locomotion StateMachine (Simple)"))
                    {
                        const std::string before = captureTreeJson(target);
                        applyLocomotionPreset(*engine_, target, false);
                        pushTreeUndo(target, "Apply Simple SM Preset", before);
                        selected_state_idx_ = -1; selected_trans_idx_ = -1;
                    }
                    if (ImGui::MenuItem("BlendSpace 1D (Idle -> Walk -> Run)"))
                    {
                        const std::string before = captureTreeJson(target);
                        applyBlendSpace1DPreset(*engine_, target);
                        pushTreeUndo(target, "Apply BlendSpace1D Preset", before);
                        active_subtab_ = 1;
                    }
                    if (ImGui::MenuItem("BlendSpace 2D (Directional XY)"))
                    {
                        const std::string before = captureTreeJson(target);
                        applyBlendSpace2DPreset(*engine_, target);
                        pushTreeUndo(target, "Apply BlendSpace2D Preset", before);
                        active_subtab_ = 1;
                    }
                    ImGui::EndPopup();
                }
                if (onSaveAnimGraph)
                {
                    ImGui::SameLine();
                    if (ImGui::Button("Save .animgraph.json")) onSaveAnimGraph(target);
                }
                ImGui::SameLine();
                ImGui::Checkbox("Tree Active", &at->tree.active);
            }

            // Live status pill on the right of the toolbar
            if (at && at->enabled && at->tree.active)
            {
                if (auto *sm = findStateMachine(at->tree.root))
                {
                    ImGui::SameLine();
                    if (sm->transitioning())
                    {
                        ImGui::TextColored(Theme::vec4(Theme::kWarning), "| %s -> %s (%.0f%%)",
                                           sm->previousState().c_str(), sm->currentState().c_str(),
                                           sm->transitionWeight() * 100.0f);
                    }
                    else
                    {
                        ImGui::TextColored(Theme::vec4(Theme::kSuccess), "| State: %s (%.2fs)",
                                           sm->currentState().empty() ? "-" : sm->currentState().c_str(),
                                           sm->stateTime());
                    }
                }
            }
            else if (ap)
            {
                ImGui::SameLine();
                ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "| Clip: %s (%.2fs)",
                                   ap->player.currentClip().c_str(), ap->player.currentTime());
            }

            ImGui::Separator();

            // ---- Sub-tabs ---------------------------------------------------
            if (ImGui::BeginTabBar("##anim_editor_tabs"))
            {
                AnimationStateMachine *sm = (at && at->tree.root) ? findStateMachine(at->tree.root) : nullptr;
                const ImGuiTabItemFlags f0 = (active_subtab_ == 0) ? ImGuiTabItemFlags_None : ImGuiTabItemFlags_None;
                if (ImGui::BeginTabItem("State Machine", nullptr, f0))
                {
                    active_subtab_ = 0;
                    if (at && sm)
                        drawStateMachineTab(target, ap, *at, *sm);
                    else
                    {
                        ImGui::Spacing();
                        ImGui::TextDisabled("Current AnimationTree root does not contain a StateMachine node.");
                        if (ImGui::Button("Create Locomotion StateMachine"))
                        {
                            const std::string before = captureTreeJson(target);
                            applyLocomotionPreset(*engine_, target, true);
                            pushTreeUndo(target, "Create StateMachine", before);
                        }
                    }
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("BlendSpace & Layers"))
                {
                    active_subtab_ = 1;
                    if (at && at->tree.root)
                        drawBlendSpaceAndLayersTab(target, ap, *at);
                    else
                        ImGui::TextDisabled("Add an AnimationTree to edit BlendSpace 1D/2D or layered bone masks.");
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Clips & Events"))
                {
                    active_subtab_ = 2;
                    drawClipsAndEventsTab(target, ap, at, io_simulation_playing);
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }
            ImGui::End();
        }

        void AnimationEditor::drawStateMachineTab(ECS::Entity entity,
                                                  ECS::AnimationPlayerComponent *ap,
                                                  ECS::AnimationTreeComponent &at,
                                                  AnimationStateMachine &sm)
        {
            ensureStatePositions(sm);
            const std::vector<std::string> clips = (ap && ap->library) ? ap->library->names() : std::vector<std::string>{};
            const ImVec2 avail = ImGui::GetContentRegionAvail();
            const float canvas_w = std::max(260.0f, avail.x * 0.64f);

            // ---- Left: Interactive State Machine Node Graph Canvas ----------
            ImGui::BeginChild("##sm_canvas_panel", ImVec2(canvas_w, 0.0f), true,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            {
                if (ImGui::SmallButton("+ State"))
                {
                    const std::string before = captureTreeJson(entity);
                    AnimationState st;
                    st.name = "State_" + std::to_string(sm.states.size() + 1);
                    st.clip = clips.empty() ? "Idle" : clips.front();
                    st.speed = 1.0f;
                    st.editor_pos = Math::Vec2(120.0f + (float)(sm.states.size() % 3) * 205.0f,
                                               66.0f + (float)(sm.states.size() / 3) * 106.0f);
                    st.has_editor_pos = true;
                    sm.states.push_back(std::move(st));
                    selected_state_idx_ = (int)sm.states.size() - 1;
                    selected_trans_idx_ = -1;
                    pushTreeUndo(entity, "Add Animation State", before);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("+ Transition") && sm.states.size() >= 2)
                {
                    const std::string before = captureTreeJson(entity);
                    const int from_idx = (selected_state_idx_ >= 0 && selected_state_idx_ < (int)sm.states.size())
                                             ? selected_state_idx_ : 0;
                    const int to_idx = (from_idx + 1) % (int)sm.states.size();
                    AnimationTransition tr;
                    tr.from = sm.states[(size_t)from_idx].name;
                    tr.to = sm.states[(size_t)to_idx].name;
                    tr.duration = 0.25f;
                    tr.advance_mode = AdvanceMode::Auto;
                    sm.transitions.push_back(std::move(tr));
                    selected_trans_idx_ = (int)sm.transitions.size() - 1;
                    selected_state_idx_ = -1;
                    pushTreeUndo(entity, "Add State Transition", before);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Auto Layout"))
                {
                    const std::string before = captureTreeJson(entity);
                    autoLayoutStates(sm);
                    pushTreeUndo(entity, "Auto Layout StateMachine", before);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Reset View"))
                {
                    canvas_pan_x_ = 12.0f;
                    canvas_pan_y_ = 6.0f;
                    canvas_zoom_ = 1.0f;
                }
                ImGui::SameLine();
                ImGui::TextDisabled("Drag nodes | Double-click to Travel | Right-drag to Pan");

                const ImVec2 c_min = ImGui::GetCursorScreenPos();
                const ImVec2 c_size = ImGui::GetContentRegionAvail();
                const ImVec2 c_max(c_min.x + std::max(60.0f, c_size.x), c_min.y + std::max(60.0f, c_size.y));

                ImGui::InvisibleButton("##sm_canvas_btn", ImVec2(c_max.x - c_min.x, c_max.y - c_min.y),
                                       ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                                       ImGuiButtonFlags_MouseButtonMiddle);
                const bool hovered = ImGui::IsItemHovered();
                ImGuiIO &io = ImGui::GetIO();
                if (hovered && (ImGui::IsMouseDragging(ImGuiMouseButton_Right) ||
                                ImGui::IsMouseDragging(ImGuiMouseButton_Middle)))
                {
                    canvas_pan_x_ += io.MouseDelta.x;
                    canvas_pan_y_ += io.MouseDelta.y;
                }
                if (hovered && std::fabs(io.MouseWheel) > 0.01f)
                    canvas_zoom_ = std::clamp(canvas_zoom_ + io.MouseWheel * 0.08f, 0.6f, 1.6f);

                ImDrawList *dl = ImGui::GetWindowDrawList();
                dl->PushClipRect(c_min, c_max, true);
                dl->AddRectFilled(c_min, c_max, Theme::kBgDarkest, 4.0f);

                // Grid lines
                const float grid_step = 28.0f * canvas_zoom_;
                const float ox = std::fmod(canvas_pan_x_, grid_step);
                const float oy = std::fmod(canvas_pan_y_, grid_step);
                for (float x = c_min.x + ox; x < c_max.x; x += grid_step)
                    dl->AddLine(ImVec2(x, c_min.y), ImVec2(x, c_max.y), IM_COL32(255, 255, 255, 10));
                for (float y = c_min.y + oy; y < c_max.y; y += grid_step)
                    dl->AddLine(ImVec2(c_min.x, y), ImVec2(c_max.x, y), IM_COL32(255, 255, 255, 10));

                auto toScreen = [&](Math::Vec2 gp) -> ImVec2 {
                    return ImVec2(c_min.x + canvas_pan_x_ + gp.x * canvas_zoom_,
                                  c_min.y + canvas_pan_y_ + gp.y * canvas_zoom_);
                };

                const float node_w = 152.0f * canvas_zoom_;
                const float node_h = 44.0f * canvas_zoom_;

                // Optional Any-State badge at top-left if any "*" transitions exist
                bool has_any_state = false;
                for (const auto &tr : sm.transitions)
                    if (tr.from == "*") { has_any_state = true; break; }
                const ImVec2 any_pos = toScreen(Math::Vec2(22.0f, 68.0f));
                const float any_w = 94.0f * canvas_zoom_;
                const float any_h = 28.0f * canvas_zoom_;
                if (has_any_state)
                {
                    const ImVec2 a1(any_pos.x + any_w, any_pos.y + any_h);
                    dl->AddRectFilled(any_pos, a1, IM_COL32(82, 54, 118, 225), 6.0f);
                    dl->AddRect(any_pos, a1, IM_COL32(174, 130, 240, 240), 6.0f, 0, 1.5f);
                    dl->AddText(ImVec2(any_pos.x + 9.0f, any_pos.y + 6.0f), Theme::kTextBright, "* Any State");
                }

                auto stateCenter = [&](const std::string &name, bool &found) -> ImVec2 {
                    if (name == "*")
                    {
                        found = true;
                        return ImVec2(any_pos.x + any_w * 0.5f, any_pos.y + any_h * 0.5f);
                    }
                    for (const auto &st : sm.states)
                    {
                        if (st.name == name)
                        {
                            found = true;
                            const ImVec2 p0 = toScreen(st.editor_pos);
                            return ImVec2(p0.x + node_w * 0.5f, p0.y + node_h * 0.5f);
                        }
                    }
                    found = false;
                    return ImVec2(0, 0);
                };

                // Draw transitions first (underneath nodes)
                int hit_trans = -1;
                float best_trans_dist = 14.0f;
                for (int ti = 0; ti < (int)sm.transitions.size(); ++ti)
                {
                    const auto &tr = sm.transitions[(size_t)ti];
                    bool f0 = false, f1 = false;
                    const ImVec2 c0 = stateCenter(tr.from, f0);
                    const ImVec2 c1 = stateCenter(tr.to, f1);
                    if (!f0 || !f1) continue;

                    float dx = c1.x - c0.x, dy = c1.y - c0.y;
                    const float len = std::max(1.0f, std::hypot(dx, dy));
                    dx /= len; dy /= len;
                    const float nx = -dy, ny = dx;
                    // Lateral offset keeps bidirectional transitions visually distinct
                    const float lat = 10.0f * canvas_zoom_;
                    const float pad = 34.0f * canvas_zoom_;
                    const ImVec2 p0(c0.x + dx * pad + nx * lat, c0.y + dy * pad + ny * lat);
                    const ImVec2 p1(c1.x - dx * pad + nx * lat, c1.y - dy * pad + ny * lat);
                    const ImVec2 mid((p0.x + p1.x) * 0.5f + nx * 12.0f * canvas_zoom_,
                                     (p0.y + p1.y) * 0.5f + ny * 12.0f * canvas_zoom_);

                    const bool is_sel = (ti == selected_trans_idx_);
                    const bool is_active = sm.transitioning() &&
                                           (tr.from == sm.previousState() || tr.from == "*") &&
                                           tr.to == sm.currentState();
                    ImU32 line_col = IM_COL32(150, 165, 188, 200);
                    if (tr.from == "*") line_col = IM_COL32(178, 134, 244, 220);
                    if (tr.mode == TransitionMode::AtEnd) line_col = IM_COL32(242, 186, 86, 220);
                    if (is_active) line_col = Theme::kSuccess;
                    if (is_sel) line_col = Theme::kAccentBright;

                    dl->AddBezierQuadratic(p0, mid, p1, line_col, is_sel || is_active ? 2.8f : 1.9f);

                    // Arrowhead at p1
                    float adx = p1.x - mid.x, ady = p1.y - mid.y;
                    const float alen = std::max(1.0f, std::hypot(adx, ady));
                    adx /= alen; ady /= alen;
                    const float ah = 8.5f * canvas_zoom_;
                    const ImVec2 tip = p1;
                    const ImVec2 w0(tip.x - adx * ah - ady * (ah * 0.55f), tip.y - ady * ah + adx * (ah * 0.55f));
                    const ImVec2 w1(tip.x - adx * ah + ady * (ah * 0.55f), tip.y - ady * ah - adx * (ah * 0.55f));
                    dl->AddTriangleFilled(tip, w0, w1, line_col);

                    // Condition label badge
                    std::string badge = tr.condition;
                    if (badge.empty())
                        badge = (tr.mode == TransitionMode::AtEnd) ? "AtEnd" : "auto";
                    const ImVec2 tsz = ImGui::CalcTextSize(badge.c_str());
                    const ImVec2 b0(mid.x - tsz.x * 0.5f - 5.0f, mid.y - tsz.y * 0.5f - 2.0f);
                    const ImVec2 b1(mid.x + tsz.x * 0.5f + 5.0f, mid.y + tsz.y * 0.5f + 2.0f);
                    dl->AddRectFilled(b0, b1, is_sel ? IM_COL32(44, 86, 128, 240) : IM_COL32(28, 33, 42, 232), 4.0f);
                    dl->AddRect(b0, b1, line_col, 4.0f);
                    dl->AddText(ImVec2(b0.x + 5.0f, b0.y + 2.0f), Theme::kTextBright, badge.c_str());

                    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                    {
                        const float d = std::min(distPointToSegment(io.MousePos, p0, mid),
                                                 distPointToSegment(io.MousePos, mid, p1));
                        if (d < best_trans_dist)
                        {
                            best_trans_dist = d;
                            hit_trans = ti;
                        }
                    }
                }

                // Draw State cards
                int hit_state = -1;
                for (int si = 0; si < (int)sm.states.size(); ++si)
                {
                    AnimationState &st = sm.states[(size_t)si];
                    const ImVec2 p0 = toScreen(st.editor_pos);
                    const ImVec2 p1(p0.x + node_w, p0.y + node_h);
                    const bool is_cur = (sm.currentState() == st.name);
                    const bool is_prev = (sm.transitioning() && sm.previousState() == st.name);
                    const bool is_sel = (si == selected_state_idx_);
                    const bool is_init = (at.tree.initial_state == st.name ||
                                          (at.tree.initial_state.empty() && si == 0));

                    const ImU32 card_bg = is_cur ? IM_COL32(34, 58, 46, 245) : Theme::kBgPanel;
                    const ImU32 hdr_bg = is_cur ? IM_COL32(48, 128, 84, 245)
                                                : (is_prev ? IM_COL32(150, 112, 42, 235)
                                                           : (st.motion ? IM_COL32(46, 94, 140, 235) : Theme::kBgElevated));
                    const ImU32 border = is_sel ? Theme::kAccentBright
                                                : (is_cur ? Theme::kSuccess : Theme::kBorder);

                    dl->AddRectFilled(p0, p1, card_bg, 6.0f);
                    dl->AddRectFilled(p0, ImVec2(p1.x, p0.y + 19.0f * canvas_zoom_), hdr_bg, 6.0f, ImDrawFlags_RoundCornersTop);
                    dl->AddRect(p0, p1, border, 6.0f, 0, is_sel || is_cur ? 2.2f : 1.2f);

                    const std::string title = (is_init ? "* " : "") + st.name;
                    const std::string tag = stateKindTag(st);
                    dl->AddText(ImVec2(p0.x + 6.0f, p0.y + 2.5f), Theme::kTextBright, title.c_str());
                    const ImVec2 tag_sz = ImGui::CalcTextSize(tag.c_str());
                    dl->AddText(ImVec2(p1.x - tag_sz.x - 6.0f, p0.y + 2.5f), IM_COL32(215, 230, 245, 220), tag.c_str());

                    const std::string sub = stateSubtitle(st);
                    dl->AddText(ImVec2(p0.x + 6.0f, p0.y + 21.0f * canvas_zoom_), Theme::kTextDim, sub.c_str());

                    // Live progress / crossfade bar at bottom of active state card
                    if (is_cur)
                    {
                        const float bar_y0 = p1.y - 6.0f;
                        const float bar_y1 = p1.y - 2.0f;
                        const float frac = sm.transitioning() ? sm.transitionWeight()
                                                              : std::fmod(std::max(0.0f, sm.stateTime()), 1.0f);
                        dl->AddRectFilled(ImVec2(p0.x + 4.0f, bar_y0), ImVec2(p1.x - 4.0f, bar_y1), Theme::kBgDarkest, 2.0f);
                        dl->AddRectFilled(ImVec2(p0.x + 4.0f, bar_y0),
                                          ImVec2(p0.x + 4.0f + (node_w - 8.0f) * std::clamp(frac, 0.0f, 1.0f), bar_y1),
                                          sm.transitioning() ? Theme::kWarning : Theme::kSuccess, 2.0f);
                    }

                    const bool mouse_in = io.MousePos.x >= p0.x && io.MousePos.x <= p1.x &&
                                          io.MousePos.y >= p0.y && io.MousePos.y <= p1.y;
                    if (hovered && mouse_in && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                        hit_state = si;
                    if (hovered && mouse_in && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                        sm.travel(st.name);
                }

                if (hit_state >= 0)
                {
                    selected_state_idx_ = hit_state;
                    selected_trans_idx_ = -1;
                    dragging_state_idx_ = hit_state;
                    drag_before_json_ = captureTreeJson(entity);
                }
                else if (hit_trans >= 0)
                {
                    selected_trans_idx_ = hit_trans;
                    selected_state_idx_ = -1;
                }

                if (dragging_state_idx_ >= 0 && dragging_state_idx_ < (int)sm.states.size())
                {
                    if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
                    {
                        sm.states[(size_t)dragging_state_idx_].editor_pos.x += io.MouseDelta.x / canvas_zoom_;
                        sm.states[(size_t)dragging_state_idx_].editor_pos.y += io.MouseDelta.y / canvas_zoom_;
                        sm.states[(size_t)dragging_state_idx_].has_editor_pos = true;
                    }
                    else
                    {
                        pushTreeUndo(entity, "Move Animation State", drag_before_json_);
                        dragging_state_idx_ = -1;
                        drag_before_json_.clear();
                    }
                }

                dl->PopClipRect();
            }
            ImGui::EndChild();

            // ---- Right: Live Parameters & Selected State / Transition --------
            ImGui::SameLine();
            ImGui::BeginChild("##sm_props_panel", ImVec2(0.0f, 0.0f), true);
            {
                if (ImGui::CollapsingHeader("Live Parameters & Triggers", ImGuiTreeNodeFlags_DefaultOpen))
                {
                    // Float parameters
                    std::vector<std::string> float_keys;
                    for (const auto &kv : at.tree.parameters()) float_keys.push_back(kv.first);
                    std::sort(float_keys.begin(), float_keys.end());
                    for (const auto &key : float_keys)
                    {
                        float val = at.tree.getParameter(key, 0.0f);
                        ImGui::SetNextItemWidth(135.0f);
                        if (ImGui::SliderFloat((key + "##fp").c_str(), &val, -1.0f, 1.5f, "%.2f"))
                        {
                            at.tree.setParameter(key, val);
                            sm.setFloat(key, val);
                        }
                    }
                    // Bool parameters
                    std::vector<std::string> bool_keys;
                    for (const auto &kv : at.tree.boolParameters()) bool_keys.push_back(kv.first);
                    std::sort(bool_keys.begin(), bool_keys.end());
                    for (const auto &key : bool_keys)
                    {
                        bool val = at.tree.getBool(key, false);
                        if (ImGui::Checkbox((key + "##bp").c_str(), &val))
                        {
                            at.tree.setBool(key, val);
                            sm.setCondition(key, val);
                        }
                    }
                    // Quick trigger buttons discovered from transition conditions
                    std::unordered_set<std::string> seen_triggers;
                    bool first_trig = true;
                    for (const auto &tr : sm.transitions)
                    {
                        const std::string &c = tr.condition;
                        if (c.empty() || c[0] == '!' || c.find('>') != std::string::npos ||
                            c.find('<') != std::string::npos || c.find('=') != std::string::npos)
                            continue;
                        if (at.tree.hasBool(c) || seen_triggers.count(c)) continue;
                        seen_triggers.insert(c);
                        if (!first_trig) ImGui::SameLine();
                        first_trig = false;
                        if (ImGui::SmallButton(("Trigger: " + c).c_str()))
                        {
                            at.tree.trigger(c);
                            sm.trigger(c);
                        }
                    }
                    // Add new parameter / trigger
                    ImGui::SetNextItemWidth(96.0f);
                    ImGui::InputText("##new_param", new_param_name_, sizeof(new_param_name_));
                    ImGui::SameLine();
                    if (ImGui::SmallButton("+Float") && new_param_name_[0])
                        at.tree.setParameter(new_param_name_, 0.0f);
                    ImGui::SameLine();
                    if (ImGui::SmallButton("+Bool") && new_param_name_[0])
                        at.tree.setBool(new_param_name_, false);
                }

                if (selected_state_idx_ >= 0 && selected_state_idx_ < (int)sm.states.size() &&
                    ImGui::CollapsingHeader("Selected State", ImGuiTreeNodeFlags_DefaultOpen))
                {
                    AnimationState &st = sm.states[(size_t)selected_state_idx_];
                    char nbuf[64] = {};
                    std::snprintf(nbuf, sizeof(nbuf), "%s", st.name.c_str());
                    if (ImGui::InputText("Name##st", nbuf, sizeof(nbuf), ImGuiInputTextFlags_EnterReturnsTrue) && nbuf[0])
                    {
                        const std::string before = captureTreeJson(entity);
                        const std::string old_name = st.name;
                        st.name = nbuf;
                        for (auto &tr : sm.transitions)
                        {
                            if (tr.from == old_name) tr.from = st.name;
                            if (tr.to == old_name) tr.to = st.name;
                        }
                        if (at.tree.initial_state == old_name) at.tree.initial_state = st.name;
                        pushTreeUndo(entity, "Rename Animation State", before);
                    }
                    int mtype = !st.motion ? 0
                                           : (dynamic_cast<BlendSpace1DNode *>(st.motion.get()) ? 1
                                              : (dynamic_cast<BlendSpace2DNode *>(st.motion.get()) ? 2 : 0));
                    const char *mtypes[] = {"Single Clip", "BlendSpace 1D", "BlendSpace 2D"};
                    if (ImGui::Combo("Motion##st", &mtype, mtypes, 3))
                    {
                        const std::string before = captureTreeJson(entity);
                        if (mtype == 0)
                        {
                            st.motion.reset();
                            if (st.clip.empty() && !clips.empty()) st.clip = clips.front();
                        }
                        else if (mtype == 1)
                        {
                            auto bs = std::make_shared<BlendSpace1DNode>();
                            bs->parameter = "speed";
                            auto c0 = std::make_shared<ClipNode>(); c0->clip = pickClip(clips, {"Idle"}, st.clip);
                            auto c1 = std::make_shared<ClipNode>(); c1->clip = pickClip(clips, {"Walk"}, c0->clip);
                            auto c2 = std::make_shared<ClipNode>(); c2->clip = pickClip(clips, {"Run", "Walk"}, c1->clip);
                            bs->addPoint(0.0f, c0); bs->addPoint(0.5f, c1); bs->addPoint(1.0f, c2);
                            st.motion = bs;
                            if (!at.tree.hasParameter("speed")) at.tree.setParameter("speed", 0.0f);
                        }
                        else
                        {
                            auto bs2 = std::make_shared<BlendSpace2DNode>();
                            bs2->parameter_x = "move_x"; bs2->parameter_y = "move_y";
                            auto c0 = std::make_shared<ClipNode>(); c0->clip = pickClip(clips, {"Idle"}, st.clip);
                            auto c1 = std::make_shared<ClipNode>(); c1->clip = pickClip(clips, {"Walk"}, c0->clip);
                            auto c2 = std::make_shared<ClipNode>(); c2->clip = pickClip(clips, {"Run", "Walk"}, c1->clip);
                            bs2->addPoint(Math::Vec2(0.0f, 0.0f), c0);
                            bs2->addPoint(Math::Vec2(0.0f, 0.5f), c1);
                            bs2->addPoint(Math::Vec2(0.0f, 1.0f), c2);
                            st.motion = bs2;
                            if (!at.tree.hasParameter("move_x")) at.tree.setParameter("move_x", 0.0f);
                            if (!at.tree.hasParameter("move_y")) at.tree.setParameter("move_y", 0.0f);
                        }
                        pushTreeUndo(entity, "Change State Motion Type", before);
                    }
                    if (!st.motion)
                    {
                        if (ImGui::BeginCombo("Clip##st", st.clip.c_str()))
                        {
                            for (const auto &c : clips)
                            {
                                if (ImGui::Selectable(c.c_str(), st.clip == c))
                                {
                                    const std::string before = captureTreeJson(entity);
                                    st.clip = c;
                                    pushTreeUndo(entity, "Change State Clip", before);
                                }
                            }
                            ImGui::EndCombo();
                        }
                    }
                    else
                    {
                        ImGui::TextDisabled("Edit points in 'BlendSpace & Layers' tab.");
                    }
                    ImGui::DragFloat("Speed##st", &st.speed, 0.02f, 0.05f, 4.0f, "%.2f");
                    if (ImGui::SmallButton("Travel Now")) sm.travel(st.name);
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Set Initial"))
                    {
                        const std::string before = captureTreeJson(entity);
                        at.tree.initial_state = st.name;
                        pushTreeUndo(entity, "Set Initial State", before);
                    }
                    if (sm.states.size() > 1)
                    {
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Delete"))
                        {
                            const std::string before = captureTreeJson(entity);
                            const std::string del_name = st.name;
                            sm.states.erase(sm.states.begin() + selected_state_idx_);
                            sm.transitions.erase(std::remove_if(sm.transitions.begin(), sm.transitions.end(),
                                [&](const AnimationTransition &tr) { return tr.from == del_name || tr.to == del_name; }),
                                sm.transitions.end());
                            selected_state_idx_ = -1;
                            pushTreeUndo(entity, "Delete Animation State", before);
                        }
                    }
                }
                else if (selected_trans_idx_ >= 0 && selected_trans_idx_ < (int)sm.transitions.size() &&
                         ImGui::CollapsingHeader("Selected Transition", ImGuiTreeNodeFlags_DefaultOpen))
                {
                    AnimationTransition &tr = sm.transitions[(size_t)selected_trans_idx_];
                    if (ImGui::BeginCombo("From##tr", tr.from.c_str()))
                    {
                        if (ImGui::Selectable("* (Any State)", tr.from == "*"))
                        {
                            const std::string before = captureTreeJson(entity);
                            tr.from = "*";
                            pushTreeUndo(entity, "Edit Transition From", before);
                        }
                        for (const auto &st : sm.states)
                        {
                            if (ImGui::Selectable(st.name.c_str(), tr.from == st.name))
                            {
                                const std::string before = captureTreeJson(entity);
                                tr.from = st.name;
                                pushTreeUndo(entity, "Edit Transition From", before);
                            }
                        }
                        ImGui::EndCombo();
                    }
                    if (ImGui::BeginCombo("To##tr", tr.to.c_str()))
                    {
                        for (const auto &st : sm.states)
                        {
                            if (ImGui::Selectable(st.name.c_str(), tr.to == st.name))
                            {
                                const std::string before = captureTreeJson(entity);
                                tr.to = st.name;
                                pushTreeUndo(entity, "Edit Transition To", before);
                            }
                        }
                        ImGui::EndCombo();
                    }
                    char cbuf[128] = {};
                    std::snprintf(cbuf, sizeof(cbuf), "%s", tr.condition.c_str());
                    if (ImGui::InputText("Condition##tr", cbuf, sizeof(cbuf))) tr.condition = cbuf;
                    const char *modes[] = {"Immediate", "Sync", "AtEnd"};
                    int md = (int)tr.mode;
                    if (ImGui::Combo("Mode##tr", &md, modes, 3)) tr.mode = (TransitionMode)md;
                    const char *advs[] = {"Disabled", "Enabled", "Auto"};
                    int ad = (int)tr.advance_mode;
                    if (ImGui::Combo("Advance##tr", &ad, advs, 3)) tr.advance_mode = (AdvanceMode)ad;
                    ImGui::DragFloat("Duration##tr", &tr.duration, 0.01f, 0.0f, 3.0f, "%.2fs");
                    ImGui::DragInt("Priority##tr", &tr.priority, 1.0f, 0, 100);
                    ImGui::Checkbox("Reset Target Time##tr", &tr.reset);
                    if (ImGui::SmallButton("Delete Transition"))
                    {
                        const std::string before = captureTreeJson(entity);
                        sm.transitions.erase(sm.transitions.begin() + selected_trans_idx_);
                        selected_trans_idx_ = -1;
                        pushTreeUndo(entity, "Delete State Transition", before);
                    }
                }
            }
            ImGui::EndChild();
        }

        void AnimationEditor::drawBlendSpaceAndLayersTab(ECS::Entity entity,
                                                         ECS::AnimationPlayerComponent *ap,
                                                         ECS::AnimationTreeComponent &at)
        {
            std::vector<DiscoveredBlendNode> nodes;
            collectBlendNodes(at.tree.root, "", nodes);
            if (nodes.empty())
            {
                ImGui::TextDisabled("No BlendSpace1D, BlendSpace2D, Blend2, or Add2 nodes in current AnimationTree.");
                if (ImGui::Button("Switch to BlendSpace 1D"))
                {
                    const std::string before = captureTreeJson(entity);
                    applyBlendSpace1DPreset(*engine_, entity);
                    pushTreeUndo(entity, "Switch to BlendSpace1D", before);
                }
                ImGui::SameLine();
                if (ImGui::Button("Switch to BlendSpace 2D"))
                {
                    const std::string before = captureTreeJson(entity);
                    applyBlendSpace2DPreset(*engine_, entity);
                    pushTreeUndo(entity, "Switch to BlendSpace2D", before);
                }
                return;
            }
            if (selected_blend_node_idx_ < 0 || selected_blend_node_idx_ >= (int)nodes.size())
                selected_blend_node_idx_ = 0;

            ImGui::SetNextItemWidth(300.0f);
            if (ImGui::BeginCombo("Target Node", nodes[(size_t)selected_blend_node_idx_].label.c_str()))
            {
                for (int i = 0; i < (int)nodes.size(); ++i)
                    if (ImGui::Selectable((nodes[(size_t)i].label + "##bn" + std::to_string(i)).c_str(),
                                          i == selected_blend_node_idx_))
                    {
                        selected_blend_node_idx_ = i;
                        selected_bs_point_idx_ = 0;
                    }
                ImGui::EndCombo();
            }
            ImGui::Separator();

            const std::vector<std::string> clips = (ap && ap->library) ? ap->library->names() : std::vector<std::string>{};
            const auto *sk = engine_->world().getComponent<ECS::SkeletonComponent>(entity);
            auto target_node = nodes[(size_t)selected_blend_node_idx_].node;

            // ---- BlendSpace 1D Interactive Bar ------------------------------
            if (auto bs1 = std::dynamic_pointer_cast<BlendSpace1DNode>(target_node))
            {
                char pbuf[64] = {};
                std::snprintf(pbuf, sizeof(pbuf), "%s", bs1->parameter.c_str());
                ImGui::SetNextItemWidth(160.0f);
                if (ImGui::InputText("Parameter", pbuf, sizeof(pbuf))) bs1->parameter = pbuf;
                float cur_v = (!bs1->parameter.empty() && at.tree.hasParameter(bs1->parameter))
                    ? at.tree.getParameter(bs1->parameter, bs1->position) : bs1->position;

                float lo = 0.0f, hi = 1.0f;
                for (const auto &pt : bs1->points) { lo = std::min(lo, pt.pos); hi = std::max(hi, pt.pos); }
                if (hi - lo < 0.1f) hi = lo + 1.0f;

                ImGui::SameLine();
                ImGui::SetNextItemWidth(180.0f);
                if (ImGui::SliderFloat("Value", &cur_v, lo, hi, "%.2f"))
                {
                    bs1->position = cur_v;
                    if (!bs1->parameter.empty()) at.tree.setParameter(bs1->parameter, cur_v);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("+ Point"))
                {
                    const std::string before = captureTreeJson(entity);
                    auto cn = std::make_shared<ClipNode>();
                    cn->clip = clips.empty() ? "Idle" : clips.front();
                    bs1->addPoint(cur_v, cn);
                    pushTreeUndo(entity, "Add BlendSpace1D Point", before);
                }

                // Interactive visual 1D track
                const ImVec2 p0 = ImGui::GetCursorScreenPos();
                const float w = std::max(240.0f, ImGui::GetContentRegionAvail().x - 8.0f);
                const float h = 58.0f;
                ImGui::InvisibleButton("##bs1_track", ImVec2(w, h));
                const bool track_active = ImGui::IsItemActive();
                if (track_active)
                {
                    const float f = std::clamp((ImGui::GetIO().MousePos.x - (p0.x + 14.0f)) / std::max(1.0f, w - 28.0f), 0.0f, 1.0f);
                    cur_v = lo + f * (hi - lo);
                    bs1->position = cur_v;
                    if (!bs1->parameter.empty()) at.tree.setParameter(bs1->parameter, cur_v);
                }

                ImDrawList *dl = ImGui::GetWindowDrawList();
                dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), Theme::kBgDarkest, 5.0f);
                dl->AddRect(p0, ImVec2(p0.x + w, p0.y + h), Theme::kBorder, 5.0f);
                const float axis_y = p0.y + 30.0f;
                dl->AddLine(ImVec2(p0.x + 14.0f, axis_y), ImVec2(p0.x + w - 14.0f, axis_y), IM_COL32(115, 130, 152, 200), 2.5f);

                for (int i = 0; i < (int)bs1->points.size(); ++i)
                {
                    const auto &pt = bs1->points[(size_t)i];
                    const float f = (pt.pos - lo) / (hi - lo);
                    const float x = p0.x + 14.0f + f * (w - 28.0f);
                    const bool sel = (i == selected_bs_point_idx_);
                    const ImU32 col = sel ? Theme::kNodeVfx : Theme::kAccentBright;
                    dl->AddQuadFilled(ImVec2(x, axis_y - 7.0f), ImVec2(x + 7.0f, axis_y),
                                      ImVec2(x, axis_y + 7.0f), ImVec2(x - 7.0f, axis_y), col);
                    std::string nm = "Node";
                    if (auto *cn = dynamic_cast<ClipNode *>(pt.node.get())) nm = cn->clip;
                    char lbl[64];
                    std::snprintf(lbl, sizeof(lbl), "%s (%.2f)", nm.c_str(), pt.pos);
                    dl->AddText(ImVec2(x - 24.0f, p0.y + 5.0f), Theme::kTextBright, lbl);
                    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                        std::hypot(ImGui::GetIO().MousePos.x - x, ImGui::GetIO().MousePos.y - axis_y) < 12.0f)
                        selected_bs_point_idx_ = i;
                }
                const float cf = std::clamp((cur_v - lo) / (hi - lo), 0.0f, 1.0f);
                const float cx = p0.x + 14.0f + cf * (w - 28.0f);
                dl->AddLine(ImVec2(cx, p0.y + 4.0f), ImVec2(cx, p0.y + h - 4.0f), Theme::kSuccess, 2.5f);
                dl->AddCircleFilled(ImVec2(cx, axis_y), 5.0f, Theme::kSuccess);

                if (selected_bs_point_idx_ >= 0 && selected_bs_point_idx_ < (int)bs1->points.size())
                {
                    auto &pt = bs1->points[(size_t)selected_bs_point_idx_];
                    ImGui::SetNextItemWidth(120.0f);
                    ImGui::DragFloat("Point Pos", &pt.pos, 0.02f, -10.0f, 10.0f, "%.2f");
                    if (auto *cn = dynamic_cast<ClipNode *>(pt.node.get()))
                    {
                        ImGui::SameLine();
                        ImGui::SetNextItemWidth(150.0f);
                        if (ImGui::BeginCombo("Point Clip", cn->clip.c_str()))
                        {
                            for (const auto &c : clips)
                                if (ImGui::Selectable(c.c_str(), cn->clip == c)) cn->clip = c;
                            ImGui::EndCombo();
                        }
                    }
                    if (bs1->points.size() > 1)
                    {
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Remove Point"))
                        {
                            const std::string before = captureTreeJson(entity);
                            bs1->points.erase(bs1->points.begin() + selected_bs_point_idx_);
                            selected_bs_point_idx_ = 0;
                            pushTreeUndo(entity, "Remove BlendSpace1D Point", before);
                        }
                    }
                }
            }
            // ---- BlendSpace 2D Interactive XY Pad ---------------------------
            else if (auto bs2 = std::dynamic_pointer_cast<BlendSpace2DNode>(target_node))
            {
                float cur_x = (!bs2->parameter_x.empty() && at.tree.hasParameter(bs2->parameter_x))
                    ? at.tree.getParameter(bs2->parameter_x, bs2->position.x) : bs2->position.x;
                float cur_y = (!bs2->parameter_y.empty() && at.tree.hasParameter(bs2->parameter_y))
                    ? at.tree.getParameter(bs2->parameter_y, bs2->position.y) : bs2->position.y;

                const float pad_w = 240.0f, pad_h = 165.0f;
                const ImVec2 p0 = ImGui::GetCursorScreenPos();
                const ImVec2 p1(p0.x + pad_w, p0.y + pad_h);
                ImGui::InvisibleButton("##bs2_pad", ImVec2(pad_w, pad_h));
                const bool dragging_pad = ImGui::IsItemActive();

                float min_x = -1.0f, max_x = 1.0f, min_y = -1.0f, max_y = 1.0f;
                for (const auto &pt : bs2->points)
                {
                    min_x = std::min(min_x, pt.pos.x); max_x = std::max(max_x, pt.pos.x);
                    min_y = std::min(min_y, pt.pos.y); max_y = std::max(max_y, pt.pos.y);
                }
                if (dragging_pad)
                {
                    const float fx = std::clamp((ImGui::GetIO().MousePos.x - p0.x) / pad_w, 0.0f, 1.0f);
                    const float fy = 1.0f - std::clamp((ImGui::GetIO().MousePos.y - p0.y) / pad_h, 0.0f, 1.0f);
                    cur_x = min_x + fx * (max_x - min_x);
                    cur_y = min_y + fy * (max_y - min_y);
                    bs2->position = Math::Vec2(cur_x, cur_y);
                    if (!bs2->parameter_x.empty()) at.tree.setParameter(bs2->parameter_x, cur_x);
                    if (!bs2->parameter_y.empty()) at.tree.setParameter(bs2->parameter_y, cur_y);
                }

                ImDrawList *dl = ImGui::GetWindowDrawList();
                dl->PushClipRect(p0, p1, true);
                dl->AddRectFilled(p0, p1, Theme::kBgDarkest, 5.0f);
                dl->AddRect(p0, p1, Theme::kBorder, 5.0f);
                auto mapPt = [&](Math::Vec2 v) -> ImVec2 {
                    const float fx = (v.x - min_x) / std::max(1e-4f, max_x - min_x);
                    const float fy = (v.y - min_y) / std::max(1e-4f, max_y - min_y);
                    return ImVec2(p0.x + 12.0f + fx * (pad_w - 24.0f),
                                  p1.y - 12.0f - fy * (pad_h - 24.0f));
                };
                const ImVec2 orig = mapPt(Math::Vec2(0.0f, 0.0f));
                dl->AddLine(ImVec2(p0.x, orig.y), ImVec2(p1.x, orig.y), IM_COL32(255, 255, 255, 28));
                dl->AddLine(ImVec2(orig.x, p0.y), ImVec2(orig.x, p1.y), IM_COL32(255, 255, 255, 28));

                // Compute live inverse-distance weights to visualize influence halos
                std::vector<float> weights(bs2->points.size(), 0.0f);
                float wsum = 0.0f;
                for (size_t i = 0; i < bs2->points.size(); ++i)
                {
                    const float dx = cur_x - bs2->points[i].pos.x, dy = cur_y - bs2->points[i].pos.y;
                    weights[i] = 1.0f / (dx * dx + dy * dy + 1e-4f);
                    wsum += weights[i];
                }
                for (int i = 0; i < (int)bs2->points.size(); ++i)
                {
                    const float wn = wsum > 0.0f ? weights[(size_t)i] / wsum : 0.0f;
                    const ImVec2 sp = mapPt(bs2->points[(size_t)i].pos);
                    const bool sel = (i == selected_bs_point_idx_);
                    dl->AddCircleFilled(sp, 6.0f + wn * 22.0f, IM_COL32(71, 140, 191, (int)(28 + wn * 95)));
                    dl->AddCircleFilled(sp, sel ? 6.0f : 4.5f, sel ? Theme::kNodeVfx : Theme::kAccentBright);
                    std::string nm = "Node";
                    if (auto *cn = dynamic_cast<ClipNode *>(bs2->points[(size_t)i].node.get())) nm = cn->clip;
                    const ImVec2 tsz = ImGui::CalcTextSize(nm.c_str());
                    float lx = sp.x + 7.0f;
                    if (lx + tsz.x > p1.x - 4.0f) lx = sp.x - tsz.x - 7.0f;
                    float ly = std::clamp(sp.y - tsz.y * 0.5f, p0.y + 3.0f, p1.y - tsz.y - 3.0f);
                    dl->AddText(ImVec2(lx, ly), Theme::kTextBright, nm.c_str());
                    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                        std::hypot(ImGui::GetIO().MousePos.x - sp.x, ImGui::GetIO().MousePos.y - sp.y) < 11.0f)
                        selected_bs_point_idx_ = i;
                }
                const ImVec2 cur_sp = mapPt(Math::Vec2(cur_x, cur_y));
                dl->AddCircleFilled(cur_sp, 5.5f, Theme::kSuccess);
                dl->AddCircle(cur_sp, 9.0f, Theme::kSuccess, 0, 1.5f);
                dl->PopClipRect();

                ImGui::SameLine();
                ImGui::BeginGroup();
                {
                    char px[64] = {}, py[64] = {};
                    std::snprintf(px, sizeof(px), "%s", bs2->parameter_x.c_str());
                    std::snprintf(py, sizeof(py), "%s", bs2->parameter_y.c_str());
                    ImGui::SetNextItemWidth(130.0f);
                    if (ImGui::InputText("Param X", px, sizeof(px))) bs2->parameter_x = px;
                    ImGui::SetNextItemWidth(130.0f);
                    if (ImGui::InputText("Param Y", py, sizeof(py))) bs2->parameter_y = py;
                    ImGui::SetNextItemWidth(130.0f);
                    if (ImGui::SliderFloat("X", &cur_x, min_x, max_x, "%.2f"))
                    {
                        bs2->position.x = cur_x;
                        if (!bs2->parameter_x.empty()) at.tree.setParameter(bs2->parameter_x, cur_x);
                    }
                    ImGui::SetNextItemWidth(130.0f);
                    if (ImGui::SliderFloat("Y", &cur_y, min_y, max_y, "%.2f"))
                    {
                        bs2->position.y = cur_y;
                        if (!bs2->parameter_y.empty()) at.tree.setParameter(bs2->parameter_y, cur_y);
                    }
                    if (ImGui::SmallButton("+ Add 2D Point"))
                    {
                        const std::string before = captureTreeJson(entity);
                        auto cn = std::make_shared<ClipNode>();
                        cn->clip = clips.empty() ? "Idle" : clips.front();
                        bs2->addPoint(Math::Vec2(cur_x, cur_y), cn);
                        selected_bs_point_idx_ = (int)bs2->points.size() - 1;
                        pushTreeUndo(entity, "Add BlendSpace2D Point", before);
                    }
                    if (selected_bs_point_idx_ >= 0 && selected_bs_point_idx_ < (int)bs2->points.size())
                    {
                        auto &pt = bs2->points[(size_t)selected_bs_point_idx_];
                        ImGui::SetNextItemWidth(130.0f);
                        ImGui::DragFloat2("Sel Pos", &pt.pos.x, 0.02f, -5.0f, 5.0f, "%.2f");
                        if (auto *cn = dynamic_cast<ClipNode *>(pt.node.get()))
                        {
                            ImGui::SetNextItemWidth(130.0f);
                            if (ImGui::BeginCombo("Sel Clip", cn->clip.c_str()))
                            {
                                for (const auto &c : clips)
                                    if (ImGui::Selectable(c.c_str(), cn->clip == c)) cn->clip = c;
                                ImGui::EndCombo();
                            }
                        }
                        if (bs2->points.size() > 1 && ImGui::SmallButton("Remove Point"))
                        {
                            const std::string before = captureTreeJson(entity);
                            bs2->points.erase(bs2->points.begin() + selected_bs_point_idx_);
                            selected_bs_point_idx_ = 0;
                            pushTreeUndo(entity, "Remove BlendSpace2D Point", before);
                        }
                    }
                }
                ImGui::EndGroup();
            }
            // ---- Blend2 / Add2 Layered Weight & Bone Mask Editor ------------
            else
            {
                float *w_ptr = nullptr;
                std::string *wparam_ptr = nullptr;
                bool *filter_ptr = nullptr;
                std::vector<int32_t> *mask_ptr = nullptr;
                if (auto b2 = std::dynamic_pointer_cast<Blend2Node>(target_node))
                {
                    w_ptr = &b2->weight; wparam_ptr = &b2->weight_parameter;
                    filter_ptr = &b2->filter_enabled; mask_ptr = &b2->bone_mask;
                }
                else if (auto a2 = std::dynamic_pointer_cast<Add2Node>(target_node))
                {
                    w_ptr = &a2->weight; wparam_ptr = &a2->weight_parameter;
                    filter_ptr = &a2->filter_enabled; mask_ptr = &a2->bone_mask;
                }
                if (w_ptr && wparam_ptr && filter_ptr && mask_ptr)
                {
                    float cur_w = (!wparam_ptr->empty() && at.tree.hasParameter(*wparam_ptr))
                        ? at.tree.getParameter(*wparam_ptr, *w_ptr) : *w_ptr;
                    ImGui::SetNextItemWidth(190.0f);
                    if (ImGui::SliderFloat("Layer Weight", &cur_w, 0.0f, 1.0f, "%.2f"))
                    {
                        *w_ptr = cur_w;
                        if (!wparam_ptr->empty()) at.tree.setParameter(*wparam_ptr, cur_w);
                    }
                    ImGui::SameLine();
                    char wpbuf[64] = {};
                    std::snprintf(wpbuf, sizeof(wpbuf), "%s", wparam_ptr->c_str());
                    ImGui::SetNextItemWidth(150.0f);
                    if (ImGui::InputText("Weight Param", wpbuf, sizeof(wpbuf))) *wparam_ptr = wpbuf;

                    if (ImGui::Checkbox("Enable Bone Mask Filter", filter_ptr))
                    {
                        if (*filter_ptr && mask_ptr->empty()) *mask_ptr = defaultUpperBodyMask(sk);
                    }
                    if (*filter_ptr)
                    {
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Upper Body")) *mask_ptr = defaultUpperBodyMask(sk);
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Lower Body")) *mask_ptr = defaultLowerBodyMask(sk);
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Arms Only")) *mask_ptr = defaultArmsMask(sk);
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Clear")) mask_ptr->clear();

                        std::unordered_set<int32_t> active_bones(mask_ptr->begin(), mask_ptr->end());
                        const size_t bone_count = (sk && sk->model) ? sk->model->nodes.size() : 16;
                        ImGui::BeginChild("##bone_mask_grid", ImVec2(0, 96.0f), true);
                        for (size_t bi = 0; bi < bone_count; ++bi)
                        {
                            std::string bname = (sk && sk->model && !sk->model->nodes[bi].name.empty())
                                ? sk->model->nodes[bi].name : ("Bone_" + std::to_string(bi));
                            bool on = active_bones.count((int32_t)bi) != 0;
                            if (bi % 4 != 0) ImGui::SameLine();
                            if (ImGui::Checkbox((bname + "##bm" + std::to_string(bi)).c_str(), &on))
                            {
                                const std::string before = captureTreeJson(entity);
                                if (on) active_bones.insert((int32_t)bi);
                                else active_bones.erase((int32_t)bi);
                                mask_ptr->assign(active_bones.begin(), active_bones.end());
                                std::sort(mask_ptr->begin(), mask_ptr->end());
                                pushTreeUndo(entity, "Toggle Bone Mask", before);
                            }
                        }
                        ImGui::EndChild();
                    }
                }
            }
        }

        void AnimationEditor::drawClipsAndEventsTab(ECS::Entity entity,
                                                    ECS::AnimationPlayerComponent *ap,
                                                    ECS::AnimationTreeComponent *at,
                                                    bool &io_simulation_playing)
        {
            if (!ap || !ap->library)
            {
                ImGui::TextDisabled("No AnimationLibrary loaded on this entity.");
                return;
            }
            const std::vector<std::string> clips = ap->library->names();
            if (clips.empty())
            {
                ImGui::TextDisabled("AnimationLibrary has no clips.");
                return;
            }
            if (selected_clip_name_.empty() || !ap->library->contains(selected_clip_name_))
                selected_clip_name_ = ap->player.currentClip().empty() ? clips.front() : ap->player.currentClip();

            const ImVec2 avail = ImGui::GetContentRegionAvail();
            ImGui::BeginChild("##clip_list", ImVec2(175.0f, 0.0f), true);
            for (const auto &c : clips)
            {
                auto clip_ptr = ap->library->find(c);
                char row[96];
                std::snprintf(row, sizeof(row), "%s (%.2fs)##cl_%s",
                              c.c_str(), clip_ptr ? clip_ptr->duration : 0.0f, c.c_str());
                if (ImGui::Selectable(row, selected_clip_name_ == c))
                {
                    selected_clip_name_ = c;
                    selected_event_idx_ = -1;
                }
            }
            ImGui::EndChild();

            ImGui::SameLine();
            ImGui::BeginChild("##clip_timeline", ImVec2(0.0f, 0.0f), true);
            auto clip = ap->library->find(selected_clip_name_);
            if (clip)
            {
                if (ImGui::SmallButton("Play Clip"))
                {
                    if (at) at->tree.active = false;
                    ap->player.play(selected_clip_name_);
                    io_simulation_playing = true;
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("CrossFade 0.25s"))
                {
                    if (at) at->tree.active = false;
                    ap->player.crossFade(selected_clip_name_, 0.25f);
                    io_simulation_playing = true;
                }
                ImGui::SameLine();
                float spd = ap->player.speed();
                ImGui::SetNextItemWidth(90.0f);
                if (ImGui::DragFloat("Speed", &spd, 0.05f, -3.0f, 3.0f, "%.2fx")) ap->player.setSpeed(spd);
                ImGui::SameLine();
                ImGui::TextDisabled("Tracks: %zu | Events: %zu", clip->tracks.size(), clip->events.size());

                const float dur = std::max(0.05f, clip->duration);
                float cur_t = (ap->player.currentClip() == selected_clip_name_)
                    ? clip->resolveTime(ap->player.currentTime()) : 0.0f;

                // Interactive scrub ruler + golden event pins
                const ImVec2 r0 = ImGui::GetCursorScreenPos();
                const float rw = std::max(200.0f, ImGui::GetContentRegionAvail().x - 8.0f);
                const float rh = 44.0f;
                ImGui::InvisibleButton("##clip_scrub", ImVec2(rw, rh));
                if (ImGui::IsItemActive())
                {
                    const float f = std::clamp((ImGui::GetIO().MousePos.x - r0.x) / rw, 0.0f, 1.0f);
                    cur_t = f * dur;
                    if (at) at->tree.active = false;
                    if (ap->player.currentClip() != selected_clip_name_) ap->player.play(selected_clip_name_, cur_t);
                    else ap->player.seek(cur_t);
                }

                ImDrawList *dl = ImGui::GetWindowDrawList();
                dl->AddRectFilled(r0, ImVec2(r0.x + rw, r0.y + rh), Theme::kBgDarkest, 4.0f);
                dl->AddRect(r0, ImVec2(r0.x + rw, r0.y + rh), Theme::kBorder, 4.0f);
                for (int tick = 0; tick <= 8; ++tick)
                {
                    const float f = (float)tick / 8.0f;
                    const float tx = r0.x + f * rw;
                    dl->AddLine(ImVec2(tx, r0.y + rh - 10.0f), ImVec2(tx, r0.y + rh), IM_COL32(130, 145, 165, 120));
                    char tlbl[16];
                    std::snprintf(tlbl, sizeof(tlbl), "%.2f", f * dur);
                    dl->AddText(ImVec2(tx + 2.0f, r0.y + 3.0f), Theme::kTextDim, tlbl);
                }

                // Gather editable overlay events (stored in AnimationTree::clipEvents so .glb stays immutable)
                std::vector<AnimationEvent> overlay_events;
                if (at)
                {
                    auto it = at->tree.clipEvents().find(selected_clip_name_);
                    if (it != at->tree.clipEvents().end()) overlay_events = it->second;
                }
                const auto &draw_events = !overlay_events.empty() ? overlay_events : clip->events;
                for (int ei = 0; ei < (int)draw_events.size(); ++ei)
                {
                    const auto &ev = draw_events[(size_t)ei];
                    const float ex = r0.x + std::clamp(ev.time / dur, 0.0f, 1.0f) * rw;
                    const float ey = r0.y + rh * 0.62f;
                    const bool sel = (ei == selected_event_idx_);
                    dl->AddQuadFilled(ImVec2(ex, ey - 7.0f), ImVec2(ex + 7.0f, ey),
                                      ImVec2(ex, ey + 7.0f), ImVec2(ex - 7.0f, ey),
                                      sel ? Theme::kAccentBright : Theme::kNodeVfx);
                    dl->AddText(ImVec2(ex + 8.0f, ey - 7.0f), Theme::kTextBright, ev.name.c_str());
                    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                        std::hypot(ImGui::GetIO().MousePos.x - ex, ImGui::GetIO().MousePos.y - ey) < 11.0f)
                        selected_event_idx_ = ei;
                }

                const float px = r0.x + std::clamp(cur_t / dur, 0.0f, 1.0f) * rw;
                dl->AddLine(ImVec2(px, r0.y + 1.0f), ImVec2(px, r0.y + rh - 1.0f), Theme::kSuccess, 2.0f);

                // Add / Edit AnimationEvent controls
                ImGui::SetNextItemWidth(120.0f);
                ImGui::InputText("##new_ev_name", new_event_name_, sizeof(new_event_name_));
                ImGui::SameLine();
                if (ImGui::SmallButton("+ Event at Playhead") && new_event_name_[0])
                {
                    if (!at)
                    {
                        applyLocomotionPreset(*engine_, entity, false);
                        at = engine_->world().getComponent<ECS::AnimationTreeComponent>(entity);
                    }
                    if (at)
                    {
                        const std::string before = captureTreeJson(entity);
                        AnimationEvent ev;
                        ev.time = std::clamp(cur_t, 0.0f, dur);
                        ev.name = new_event_name_;
                        ev.value = 1.0f;
                        overlay_events.push_back(ev);
                        at->tree.setClipEvents(selected_clip_name_, overlay_events);
                        selected_event_idx_ = (int)overlay_events.size() - 1;
                        pushTreeUndo(entity, "Add Animation Event", before);
                    }
                }
                if (at && selected_event_idx_ >= 0 && selected_event_idx_ < (int)overlay_events.size())
                {
                    auto &ev = overlay_events[(size_t)selected_event_idx_];
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(82.0f);
                    if (ImGui::DragFloat("Time##ev", &ev.time, 0.01f, 0.0f, dur, "%.2fs"))
                        at->tree.setClipEvents(selected_clip_name_, overlay_events);
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Delete Event"))
                    {
                        const std::string before = captureTreeJson(entity);
                        overlay_events.erase(overlay_events.begin() + selected_event_idx_);
                        at->tree.setClipEvents(selected_clip_name_, overlay_events);
                        selected_event_idx_ = -1;
                        pushTreeUndo(entity, "Delete Animation Event", before);
                    }
                }

                // Live Event Monitor strip
                ImGui::Separator();
                ImGui::TextDisabled("Live Fired Events (%zu):", ap->recent_event_log.size());
                ImGui::SameLine();
                if (ImGui::SmallButton("Clear Log")) ap->recent_event_log.clear();
                for (int li = (int)ap->recent_event_log.size() - 1; li >= std::max(0, (int)ap->recent_event_log.size() - 5); --li)
                    ImGui::TextColored(Theme::vec4(Theme::kNodeVfx), "  %s", ap->recent_event_log[(size_t)li].c_str());
            }
            ImGui::EndChild();
        }
    } // namespace Editor
} // namespace Genesis
