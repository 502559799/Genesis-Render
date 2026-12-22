/*
 * Genesis Render Editor - Visual Behavior Tree & Navigation (NavMesh) Editor (P4-3)
 */
#include "editor/ui/nav_bt_editor.hpp"

#include "editor/core/component_registry.hpp"
#include "editor/core/editor_meta.hpp"
#include "editor/ui/editor_theme.hpp"
#include "navigation/behavior_tree_system.hpp"
#include "navigation/navigation_system.hpp"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>

namespace Genesis
{
    namespace Editor
    {
        namespace
        {
            using namespace Navigation;

            std::shared_ptr<BTNode> makeNode(BTNodeType type, const std::string &name)
            {
                auto n = std::make_shared<BTNode>();
                n->type = type;
                n->name = name;
                return n;
            }

            ImU32 categoryColor(BTNodeType t)
            {
                switch (t)
                {
                    case BTNodeType::Sequence:
                    case BTNodeType::Selector:
                    case BTNodeType::Parallel:
                        return IM_COL32(54, 102, 152, 240);
                    case BTNodeType::Inverter:
                    case BTNodeType::Repeater:
                    case BTNodeType::Cooldown:
                    case BTNodeType::Timeout:
                    case BTNodeType::Succeeder:
                        return IM_COL32(106, 72, 152, 240);
                    case BTNodeType::BBCheck:
                    case BTNodeType::CheckTargetInRange:
                    case BTNodeType::CheckArrived:
                        return IM_COL32(162, 118, 42, 240);
                    default:
                        return IM_COL32(42, 122, 106, 240);
                }
            }

            ImU32 statusColor(BTStatus s)
            {
                switch (s)
                {
                    case BTStatus::Running: return IM_COL32(82, 224, 255, 255);
                    case BTStatus::Success: return Theme::kSuccess;
                    case BTStatus::Failure: return Theme::kDanger;
                    default: return Theme::kBorder;
                }
            }

            float computeSubtreeWidth(const std::shared_ptr<BTNode> &n, float node_w, float h_gap)
            {
                if (!n || n->children.empty()) return node_w;
                float sum = 0.0f;
                for (size_t i = 0; i < n->children.size(); ++i)
                {
                    if (i > 0) sum += h_gap;
                    sum += computeSubtreeWidth(n->children[i], node_w, h_gap);
                }
                return std::max(node_w, sum);
            }

            void layoutSubtree(const std::shared_ptr<BTNode> &n, float left_x, float y, float node_w, float h_gap, float v_step)
            {
                if (!n) return;
                const float w = computeSubtreeWidth(n, node_w, h_gap);
                n->editor_pos = Math::Vec2(left_x + (w - node_w) * 0.5f, y);
                n->has_editor_pos = true;
                float cx = left_x;
                for (const auto &c : n->children)
                {
                    const float cw = computeSubtreeWidth(c, node_w, h_gap);
                    layoutSubtree(c, cx, y + v_step, node_w, h_gap, v_step);
                    cx += cw + h_gap;
                }
            }

            void ensureLayout(BehaviorTree &tree)
            {
                if (!tree.root) return;
                tree.assignMissingIds();
                bool any_missing = false;
                std::function<void(const std::shared_ptr<BTNode> &)> scan = [&](const std::shared_ptr<BTNode> &n) {
                    if (!n) return;
                    if (!n->has_editor_pos) any_missing = true;
                    for (const auto &c : n->children) scan(c);
                };
                scan(tree.root);
                if (any_missing) layoutSubtree(tree.root, 12.0f, 8.0f, 128.0f, 14.0f, 56.0f);
            }

            std::shared_ptr<BTNode> findNodeById(const std::shared_ptr<BTNode> &n, uint32_t id)
            {
                if (!n) return nullptr;
                if (n->id == id) return n;
                for (const auto &c : n->children)
                    if (auto found = findNodeById(c, id)) return found;
                return nullptr;
            }

            bool removeNodeById(const std::shared_ptr<BTNode> &parent, uint32_t target_id)
            {
                if (!parent) return false;
                for (auto it = parent->children.begin(); it != parent->children.end(); ++it)
                {
                    if (*it && (*it)->id == target_id)
                    {
                        parent->children.erase(it);
                        return true;
                    }
                    if (removeNodeById(*it, target_id)) return true;
                }
                return false;
            }
        } // namespace

        void NavBtEditor::initialize(Engine *engine, SelectionManager *selection, UndoRedoManager *undo_redo)
        {
            engine_ = engine;
            selection_ = selection;
            undo_redo_ = undo_redo;
        }

        void NavBtEditor::applyPatrolGuardPreset(Engine &engine, ECS::Entity entity,
                                                 const std::vector<Math::Vec3> &waypoints,
                                                 const std::string &chase_target)
        {
            ECS::World &world = engine.world();
            if (!entity.valid() || !world.isAlive(entity)) return;
            if (!world.hasComponent<ECS::NavAgentComponent>(entity))
                world.addComponent<ECS::NavAgentComponent>(entity);
            auto *bt = world.getComponent<ECS::BehaviorTreeComponent>(entity);
            if (!bt) bt = &world.addComponent<ECS::BehaviorTreeComponent>(entity);
            bt->enabled = true;
            bt->active = true;
            bt->tree = BehaviorTree{};
            bt->tree.name = "PatrolGuard";
            bt->tree.blackboard.setBool("alert", false);
            bt->tree.blackboard.setInt("patrol_index", 0);

            auto root = makeNode(BTNodeType::Selector, "Guard Root");
            // Branch 1: Chase target if within alert range
            auto chase_seq = makeNode(BTNodeType::Sequence, "Chase Branch");
            auto chk_range = makeNode(BTNodeType::CheckTargetInRange, "Target < 4.5m");
            chk_range->target_entity = chase_target;
            chk_range->range = 4.5f;
            auto set_alert = makeNode(BTNodeType::SetBB, "Set Alert");
            set_alert->bb_key = "alert"; set_alert->value = true;
            auto move_chase = makeNode(BTNodeType::MoveTo, "Intercept Target");
            move_chase->target_entity = chase_target;
            move_chase->range = 1.0f;
            chase_seq->children = {chk_range, set_alert, move_chase};

            // Branch 2: Patrol waypoints -> Wave greeting -> Short wait
            auto patrol_seq = makeNode(BTNodeType::Sequence, "Patrol Loop");
            auto clear_alert = makeNode(BTNodeType::SetBB, "Calm");
            clear_alert->bb_key = "alert"; clear_alert->value = false;
            auto patrol = makeNode(BTNodeType::Patrol, "Patrol Waypoints");
            patrol->waypoints = waypoints.empty()
                ? std::vector<Math::Vec3>{{-4.0f, 0.0f, -3.0f}, {4.0f, 0.0f, -3.0f}, {4.0f, 0.0f, 3.0f}, {-4.0f, 0.0f, 3.0f}}
                : waypoints;
            patrol->patrol_loop = true;
            auto wave = makeNode(BTNodeType::AnimTrigger, "Wave Greeting");
            wave->param_name = "wave";
            auto wait = makeNode(BTNodeType::Wait, "Pause 1.1s");
            wait->duration = 1.1f;
            patrol_seq->children = {clear_alert, patrol, wave, wait};

            root->children = {chase_seq, patrol_seq};
            bt->tree.root = root;
            bt->tree.assignMissingIds();
            layoutSubtree(bt->tree.root, 12.0f, 8.0f, 128.0f, 14.0f, 56.0f);
        }

        void NavBtEditor::applyChaserPreset(Engine &engine, ECS::Entity entity, const std::string &chase_target)
        {
            ECS::World &world = engine.world();
            if (!entity.valid() || !world.isAlive(entity)) return;
            if (!world.hasComponent<ECS::NavAgentComponent>(entity))
                world.addComponent<ECS::NavAgentComponent>(entity);
            auto *bt = world.getComponent<ECS::BehaviorTreeComponent>(entity);
            if (!bt) bt = &world.addComponent<ECS::BehaviorTreeComponent>(entity);
            bt->enabled = true;
            bt->active = true;
            bt->tree = BehaviorTree{};
            bt->tree.name = "TargetChaser";
            bt->tree.blackboard.setString("role", "chaser");

            auto root = makeNode(BTNodeType::Sequence, "Chaser Root");
            auto move = makeNode(BTNodeType::MoveTo, "Pursue Beacon");
            move->target_entity = chase_target;
            move->range = 0.9f;
            auto wave = makeNode(BTNodeType::AnimTrigger, "Celebrate");
            wave->param_name = "wave";
            auto wait = makeNode(BTNodeType::Wait, "Hold 0.8s");
            wait->duration = 0.8f;
            root->children = {move, wave, wait};
            bt->tree.root = root;
            bt->tree.assignMissingIds();
            layoutSubtree(bt->tree.root, 12.0f, 8.0f, 128.0f, 14.0f, 56.0f);
        }

        ECS::Entity NavBtEditor::resolveTargetEntity()
        {
            if (!engine_) return ECS::nullEntity();
            ECS::World &w = engine_->world();
            if (selection_ && !selection_->empty())
            {
                ECS::Entity sel = selection_->primaryEntity(w);
                if (sel.valid() && (w.hasComponent<ECS::BehaviorTreeComponent>(sel) ||
                                    w.hasComponent<ECS::NavAgentComponent>(sel)))
                {
                    pinned_uid_ = uidOf(w, sel);
                    return sel;
                }
            }
            if (pinned_uid_ != 0)
            {
                ECS::Entity e = findEntityByUid(w, pinned_uid_);
                if (e.valid() && (w.hasComponent<ECS::BehaviorTreeComponent>(e) ||
                                  w.hasComponent<ECS::NavAgentComponent>(e)))
                    return e;
            }
            ECS::Entity first = ECS::nullEntity();
            w.each<ECS::BehaviorTreeComponent>([&](ECS::Entity e, ECS::BehaviorTreeComponent &) {
                if (!first.valid()) first = e;
            });
            if (!first.valid())
            {
                w.each<ECS::NavAgentComponent>([&](ECS::Entity e, ECS::NavAgentComponent &) {
                    if (!first.valid()) first = e;
                });
            }
            if (first.valid()) pinned_uid_ = uidOf(w, first);
            return first;
        }

        std::string NavBtEditor::captureBtJson(ECS::Entity entity) const
        {
            if (!engine_ || !entity.valid()) return {};
            const auto *d = findComponentDescriptor("behavior_tree");
            if (!d || !d->has(*engine_, entity)) return {};
            return d->capture_json(*engine_, entity).dump();
        }

        void NavBtEditor::pushBtUndo(ECS::Entity entity, const std::string &label, const std::string &before_json)
        {
            if (!engine_ || !undo_redo_ || !entity.valid() || before_json.empty()) return;
            const std::string after_json = captureBtJson(entity);
            if (after_json.empty() || before_json == after_json) return;
            const uint64_t uid = uidOf(engine_->world(), entity);
            Engine *eng = engine_;
            undo_redo_->push(label,
                [eng, uid, before_json]() {
                    ECS::Entity e = findEntityByUid(eng->world(), uid);
                    if (e.valid())
                        if (const auto *d = findComponentDescriptor("behavior_tree"))
                            d->restore_json(*eng, e, nlohmann::json::parse(before_json, nullptr, false));
                },
                [eng, uid, after_json]() {
                    ECS::Entity e = findEntityByUid(eng->world(), uid);
                    if (e.valid())
                        if (const auto *d = findComponentDescriptor("behavior_tree"))
                            d->restore_json(*eng, e, nlohmann::json::parse(after_json, nullptr, false));
                });
        }

        void NavBtEditor::draw(bool &io_simulation_playing, std::function<void()> on_restart_sim)
        {
            if (!ImGui::Begin("AI & Nav Editor"))
            {
                ImGui::End();
                return;
            }
            if (!engine_) { ImGui::End(); return; }

            ECS::World &w = engine_->world();
            std::vector<ECS::Entity> agents;
            w.each<ECS::BehaviorTreeComponent>([&](ECS::Entity e, ECS::BehaviorTreeComponent &) { agents.push_back(e); });
            w.each<ECS::NavAgentComponent>([&](ECS::Entity e, ECS::NavAgentComponent &) {
                if (std::find(agents.begin(), agents.end(), e) == agents.end()) agents.push_back(e);
            });

            ECS::Entity target = resolveTargetEntity();
            ImGui::SetNextItemWidth(165.0f);
            const std::string cur_nm = target.valid() ? w.entityName(target) : "(No AI / Nav Agent)";
            if (ImGui::BeginCombo("##navbt_target", cur_nm.c_str()))
            {
                for (ECS::Entity e : agents)
                {
                    if (ImGui::Selectable((w.entityName(e) + "##nbt_" + std::to_string(e.id)).c_str(), e == target))
                    {
                        target = e;
                        pinned_uid_ = uidOf(w, e);
                        selected_node_id_ = 0;
                        fit_requested_ = true;
                        if (selection_) selection_->selectEntity(w, e, false);
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            if (Theme::iconToolbarButton("##nbt_play",
                                         io_simulation_playing ? EditorIcon::Pause : EditorIcon::Play,
                                         io_simulation_playing,
                                         io_simulation_playing ? "Pause AI & Nav Preview" : "Play AI & Nav Preview"))
            {
                io_simulation_playing = !io_simulation_playing;
            }
            ImGui::SameLine();
            if (ImGui::Button("Bake NavMesh") && engine_->hasNavigation())
            {
                engine_->navigation().bakeNavMesh(w);
                if (onLog) onLog("Baked scene NavMesh", 1);
            }

            auto *bt = target.valid() ? w.getComponent<ECS::BehaviorTreeComponent>(target) : nullptr;
            if (target.valid())
            {
                ImGui::SameLine();
                if (!bt)
                {
                    if (ImGui::Button("+ Add BehaviorTree"))
                    {
                        applyPatrolGuardPreset(*engine_, target, {});
                        bt = w.getComponent<ECS::BehaviorTreeComponent>(target);
                    }
                }
                else
                {
                    if (ImGui::Button("Presets")) ImGui::OpenPopup("##bt_presets");
                    if (ImGui::BeginPopup("##bt_presets"))
                    {
                        if (ImGui::MenuItem("Patrol & Wave Guard"))
                        {
                            const std::string before = captureBtJson(target);
                            applyPatrolGuardPreset(*engine_, target, {});
                            pushBtUndo(target, "Apply Patrol Guard BT", before);
                        }
                        if (ImGui::MenuItem("Target Chaser"))
                        {
                            const std::string before = captureBtJson(target);
                            applyChaserPreset(*engine_, target);
                            pushBtUndo(target, "Apply Chaser BT", before);
                        }
                        ImGui::EndPopup();
                    }
                    if (onSaveBehaviorTree)
                    {
                        ImGui::SameLine();
                        if (ImGui::Button("Save .bt.json")) onSaveBehaviorTree(target);
                    }
                    ImGui::SameLine();
                    ImGui::Checkbox("BT Active", &bt->active);
                    ImGui::SameLine();
                    ImGui::TextColored(Theme::vec4(statusColor(bt->last_status)), "| %s (%s)",
                                       btStatusName(bt->last_status),
                                       bt->active_node_name.empty() ? "-" : bt->active_node_name.c_str());
                }
            }
            (void)on_restart_sim;
            ImGui::Separator();

            if (ImGui::BeginTabBar("##navbt_tabs"))
            {
                if (ImGui::BeginTabItem("Behavior Tree"))
                {
                    if (target.valid() && bt && bt->tree.root)
                        drawBehaviorTreeTab(target, *bt);
                    else
                        ImGui::TextDisabled("Select an entity with BehaviorTree or choose Scene -> Load Template: Navigation & Behavior Tree Showcase (P4-3).");
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Navigation & NavMesh"))
                {
                    drawNavigationTab(target);
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }
            ImGui::End();
        }

        void NavBtEditor::drawBehaviorTreeTab(ECS::Entity entity, ECS::BehaviorTreeComponent &bt)
        {
            ensureLayout(bt.tree);
            const ImVec2 avail = ImGui::GetContentRegionAvail();
            const float canvas_w = std::max(280.0f, avail.x * 0.65f);

            // ---- Left: Interactive Live-Highlighted Behavior Tree Canvas ----
            ImGui::BeginChild("##bt_canvas", ImVec2(canvas_w, 0.0f), true,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            {
                if (ImGui::SmallButton("+ Child")) ImGui::OpenPopup("##bt_add_child");
                if (ImGui::BeginPopup("##bt_add_child"))
                {
                    auto parent = selected_node_id_ ? findNodeById(bt.tree.root, selected_node_id_) : bt.tree.root;
                    if (!parent) parent = bt.tree.root;
                    static constexpr BTNodeType kAddable[] = {
                        BTNodeType::Sequence, BTNodeType::Selector, BTNodeType::Parallel,
                        BTNodeType::Inverter, BTNodeType::Repeater, BTNodeType::Cooldown, BTNodeType::Timeout,
                        BTNodeType::BBCheck, BTNodeType::CheckTargetInRange, BTNodeType::CheckArrived,
                        BTNodeType::Wait, BTNodeType::MoveTo, BTNodeType::Patrol, BTNodeType::SetBB,
                        BTNodeType::AnimTrigger, BTNodeType::LuaCallback
                    };
                    for (BTNodeType nt : kAddable)
                    {
                        if (ImGui::MenuItem(btNodeTypeName(nt)))
                        {
                            const std::string before = captureBtJson(entity);
                            auto ch = makeNode(nt, btNodeTypeName(nt));
                            parent->children.push_back(ch);
                            bt.tree.assignMissingIds();
                            layoutSubtree(bt.tree.root, 12.0f, 8.0f, 128.0f, 14.0f, 56.0f);
                            selected_node_id_ = ch->id;
                            pushBtUndo(entity, "Add BehaviorTree Node", before);
                        }
                    }
                    ImGui::EndPopup();
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Auto Layout"))
                {
                    const std::string before = captureBtJson(entity);
                    layoutSubtree(bt.tree.root, 12.0f, 8.0f, 128.0f, 14.0f, 56.0f);
                    fit_requested_ = true;
                    pushBtUndo(entity, "Auto Layout BehaviorTree", before);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Fit View")) { fit_requested_ = true; }
                ImGui::SameLine();
                if (ImGui::SmallButton("Reset Tree")) bt.tree.reset();
                ImGui::SameLine();
                ImGui::TextDisabled("Cyan=Running | Green=Success | Red=Failure");

                const ImVec2 c0 = ImGui::GetCursorScreenPos();
                const ImVec2 csz = ImGui::GetContentRegionAvail();
                const ImVec2 c1(c0.x + std::max(60.0f, csz.x), c0.y + std::max(60.0f, csz.y));
                if (fit_requested_ && csz.x > 80.0f && csz.y > 50.0f)
                {
                    float min_x = 1e9f, min_y = 1e9f, max_x = -1e9f, max_y = -1e9f;
                    std::function<void(const std::shared_ptr<BTNode> &)> bounds = [&](const std::shared_ptr<BTNode> &n) {
                        if (!n) return;
                        min_x = std::min(min_x, n->editor_pos.x);
                        min_y = std::min(min_y, n->editor_pos.y);
                        max_x = std::max(max_x, n->editor_pos.x + 128.0f);
                        max_y = std::max(max_y, n->editor_pos.y + 38.0f);
                        for (const auto &c : n->children) bounds(c);
                    };
                    bounds(bt.tree.root);
                    if (max_x > min_x && max_y > min_y)
                    {
                        const float bw = max_x - min_x;
                        const float bh = max_y - min_y;
                        zoom_ = std::clamp(std::min((csz.x - 20.0f) / bw, (csz.y - 14.0f) / bh), 0.48f, 1.0f);
                        pan_x_ = (csz.x - bw * zoom_) * 0.5f - min_x * zoom_;
                        pan_y_ = (csz.y - bh * zoom_) * 0.5f - min_y * zoom_;
                    }
                    fit_requested_ = false;
                }
                ImGui::InvisibleButton("##bt_canvas_btn", ImVec2(c1.x - c0.x, c1.y - c0.y),
                                       ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                                       ImGuiButtonFlags_MouseButtonMiddle);
                const bool hovered = ImGui::IsItemHovered();
                ImGuiIO &io = ImGui::GetIO();
                if (hovered && (ImGui::IsMouseDragging(ImGuiMouseButton_Right) ||
                                ImGui::IsMouseDragging(ImGuiMouseButton_Middle)))
                {
                    pan_x_ += io.MouseDelta.x;
                    pan_y_ += io.MouseDelta.y;
                }
                if (hovered && std::fabs(io.MouseWheel) > 0.01f)
                    zoom_ = std::clamp(zoom_ + io.MouseWheel * 0.08f, 0.55f, 1.5f);

                ImDrawList *dl = ImGui::GetWindowDrawList();
                dl->PushClipRect(c0, c1, true);
                dl->AddRectFilled(c0, c1, Theme::kBgDarkest, 4.0f);
                const float gs = 26.0f * zoom_;
                for (float x = c0.x + std::fmod(pan_x_, gs); x < c1.x; x += gs)
                    dl->AddLine(ImVec2(x, c0.y), ImVec2(x, c1.y), IM_COL32(255, 255, 255, 9));
                for (float y = c0.y + std::fmod(pan_y_, gs); y < c1.y; y += gs)
                    dl->AddLine(ImVec2(c0.x, y), ImVec2(c1.x, y), IM_COL32(255, 255, 255, 9));

                const float nw = 128.0f * zoom_;
                const float nh = 38.0f * zoom_;
                auto toScr = [&](Math::Vec2 gp) -> ImVec2 {
                    return ImVec2(c0.x + pan_x_ + gp.x * zoom_, c0.y + pan_y_ + gp.y * zoom_);
                };

                // Draw parent -> child links
                std::function<void(const std::shared_ptr<BTNode> &)> drawEdges = [&](const std::shared_ptr<BTNode> &n) {
                    if (!n) return;
                    const ImVec2 p0 = toScr(n->editor_pos);
                    const ImVec2 bot(p0.x + nw * 0.5f, p0.y + nh);
                    for (const auto &ch : n->children)
                    {
                        if (!ch) continue;
                        const ImVec2 cp = toScr(ch->editor_pos);
                        const ImVec2 top(cp.x + nw * 0.5f, cp.y);
                        const float my = (bot.y + top.y) * 0.5f;
                        const bool active_edge = (ch->last_status == BTStatus::Running || ch->last_status == BTStatus::Success);
                        const ImU32 col = active_edge ? statusColor(ch->last_status) : IM_COL32(130, 145, 168, 175);
                        dl->AddBezierCubic(bot, ImVec2(bot.x, my), ImVec2(top.x, my), top, col, active_edge ? 2.4f : 1.5f);
                        drawEdges(ch);
                    }
                };
                drawEdges(bt.tree.root);

                // Draw node cards & hit test
                uint32_t hit_id = 0;
                std::function<void(const std::shared_ptr<BTNode> &)> drawNodes = [&](const std::shared_ptr<BTNode> &n) {
                    if (!n) return;
                    const ImVec2 p0 = toScr(n->editor_pos);
                    const ImVec2 p1(p0.x + nw, p0.y + nh);
                    const bool sel = (n->id == selected_node_id_);
                    const ImU32 st_col = statusColor(n->last_status);
                    const ImU32 bdr = sel ? Theme::kAccentBright : st_col;
                    dl->AddRectFilled(p0, p1, Theme::kBgPanel, 5.0f);
                    dl->AddRectFilled(p0, ImVec2(p1.x, p0.y + 17.0f * zoom_), categoryColor(n->type), 5.0f, ImDrawFlags_RoundCornersTop);
                    dl->AddRect(p0, p1, bdr, 5.0f, 0, (sel || n->last_status == BTStatus::Running) ? 2.3f : 1.2f);
                    dl->AddCircleFilled(ImVec2(p1.x - 8.0f, p0.y + 8.5f * zoom_), 4.0f, st_col);

                    dl->PushClipRect(p0, ImVec2(p1.x - 14.0f, p1.y), true);
                    dl->AddText(ImVec2(p0.x + 5.0f, p0.y + 2.0f), Theme::kTextBright, n->name.c_str());
                    dl->AddText(ImVec2(p0.x + 5.0f, p0.y + 19.0f * zoom_), Theme::kTextDim, btNodeTypeName(n->type));
                    dl->PopClipRect();

                    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                        io.MousePos.x >= p0.x && io.MousePos.x <= p1.x &&
                        io.MousePos.y >= p0.y && io.MousePos.y <= p1.y)
                    {
                        hit_id = n->id;
                    }
                    for (const auto &c : n->children) drawNodes(c);
                };
                drawNodes(bt.tree.root);

                if (hit_id != 0)
                {
                    selected_node_id_ = hit_id;
                    dragging_node_id_ = hit_id;
                    drag_before_json_ = captureBtJson(entity);
                }
                if (dragging_node_id_ != 0)
                {
                    if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
                    {
                        if (auto dn = findNodeById(bt.tree.root, dragging_node_id_))
                        {
                            dn->editor_pos.x += io.MouseDelta.x / zoom_;
                            dn->editor_pos.y += io.MouseDelta.y / zoom_;
                            dn->has_editor_pos = true;
                        }
                    }
                    else
                    {
                        pushBtUndo(entity, "Move BehaviorTree Node", drag_before_json_);
                        dragging_node_id_ = 0;
                        drag_before_json_.clear();
                    }
                }
                dl->PopClipRect();
            }
            ImGui::EndChild();

            // ---- Right: Live Blackboard & Selected Node Inspector -----------
            ImGui::SameLine();
            ImGui::BeginChild("##bt_props", ImVec2(0.0f, 0.0f), true);
            {
                if (ImGui::CollapsingHeader("Live Blackboard", ImGuiTreeNodeFlags_DefaultOpen))
                {
                    std::vector<std::string> keys;
                    for (const auto &kv : bt.tree.blackboard.values()) keys.push_back(kv.first);
                    std::sort(keys.begin(), keys.end());
                    for (const auto &k : keys)
                    {
                        const BlackboardValue *v = bt.tree.blackboard.find(k);
                        if (!v) continue;
                        if (const auto *b = std::get_if<bool>(v))
                        {
                            bool bv = *b;
                            if (ImGui::Checkbox((k + "##bb").c_str(), &bv)) bt.tree.blackboard.setBool(k, bv);
                        }
                        else if (const auto *i = std::get_if<int32_t>(v))
                        {
                            int iv = *i;
                            ImGui::SetNextItemWidth(110.0f);
                            if (ImGui::DragInt((k + "##bb").c_str(), &iv)) bt.tree.blackboard.setInt(k, iv);
                        }
                        else if (const auto *f = std::get_if<float>(v))
                        {
                            float fv = *f;
                            ImGui::SetNextItemWidth(110.0f);
                            if (ImGui::DragFloat((k + "##bb").c_str(), &fv, 0.05f)) bt.tree.blackboard.setFloat(k, fv);
                        }
                        else if (const auto *s = std::get_if<std::string>(v))
                        {
                            char sb[96] = {};
                            std::snprintf(sb, sizeof(sb), "%s", s->c_str());
                            ImGui::SetNextItemWidth(120.0f);
                            if (ImGui::InputText((k + "##bb").c_str(), sb, sizeof(sb))) bt.tree.blackboard.setString(k, sb);
                        }
                        else if (const auto *p = std::get_if<Math::Vec3>(v))
                        {
                            Math::Vec3 pv = *p;
                            ImGui::SetNextItemWidth(150.0f);
                            if (ImGui::DragFloat3((k + "##bb").c_str(), &pv.x, 0.1f)) bt.tree.blackboard.setVec3(k, pv);
                        }
                    }
                    ImGui::SetNextItemWidth(95.0f);
                    ImGui::InputText("##new_bb", new_bb_key_, sizeof(new_bb_key_));
                    ImGui::SameLine();
                    if (ImGui::SmallButton("+Bool") && new_bb_key_[0]) bt.tree.blackboard.setBool(new_bb_key_, false);
                    ImGui::SameLine();
                    if (ImGui::SmallButton("+Float") && new_bb_key_[0]) bt.tree.blackboard.setFloat(new_bb_key_, 0.0f);
                }

                if (auto sel = selected_node_id_ ? findNodeById(bt.tree.root, selected_node_id_) : nullptr;
                    sel && ImGui::CollapsingHeader("Selected Node", ImGuiTreeNodeFlags_DefaultOpen))
                {
                    char nbuf[64] = {};
                    std::snprintf(nbuf, sizeof(nbuf), "%s", sel->name.c_str());
                    if (ImGui::InputText("Name##btn", nbuf, sizeof(nbuf))) sel->name = nbuf;
                    ImGui::TextDisabled("Type: %s | Status: %s", btNodeTypeName(sel->type), btStatusName(sel->last_status));

                    if (sel->type == BTNodeType::MoveTo || sel->type == BTNodeType::CheckTargetInRange)
                    {
                        char tbuf[64] = {};
                        std::snprintf(tbuf, sizeof(tbuf), "%s", sel->target_entity.c_str());
                        if (ImGui::InputText("Target Entity", tbuf, sizeof(tbuf))) sel->target_entity = tbuf;
                        ImGui::DragFloat3("Target Pos", &sel->target_pos.x, 0.1f);
                        ImGui::DragFloat("Range", &sel->range, 0.1f, 0.1f, 50.0f, "%.2fm");
                    }
                    if (sel->type == BTNodeType::Wait || sel->type == BTNodeType::Cooldown || sel->type == BTNodeType::Timeout)
                        ImGui::DragFloat("Duration", &sel->duration, 0.05f, 0.0f, 30.0f, "%.2fs");
                    if (sel->type == BTNodeType::AnimTrigger || sel->type == BTNodeType::AnimSetFloat ||
                        sel->type == BTNodeType::AnimSetBool || sel->type == BTNodeType::LuaCallback)
                    {
                        char pbuf[64] = {};
                        std::snprintf(pbuf, sizeof(pbuf), "%s", sel->param_name.c_str());
                        if (ImGui::InputText("Param / Func", pbuf, sizeof(pbuf))) sel->param_name = pbuf;
                        if (sel->type == BTNodeType::AnimSetFloat) ImGui::DragFloat("Float Val", &sel->param_float, 0.05f);
                        if (sel->type == BTNodeType::AnimSetBool) ImGui::Checkbox("Bool Val", &sel->param_bool);
                    }
                    if (sel->type == BTNodeType::Patrol)
                    {
                        ImGui::Checkbox("Loop Waypoints", &sel->patrol_loop);
                        ImGui::TextDisabled("Waypoints: %zu (current #%d)", sel->waypoints.size(), sel->counter);
                    }
                    if (sel != bt.tree.root && ImGui::SmallButton("Delete Node"))
                    {
                        const std::string before = captureBtJson(entity);
                        removeNodeById(bt.tree.root, sel->id);
                        selected_node_id_ = 0;
                        pushBtUndo(entity, "Delete BehaviorTree Node", before);
                    }
                }
            }
            ImGui::EndChild();
        }

        void NavBtEditor::drawNavigationTab(ECS::Entity entity)
        {
            ECS::World &w = engine_->world();
            const ImVec2 avail = ImGui::GetContentRegionAvail();
            ImGui::BeginChild("##nav_left", ImVec2(avail.x * 0.5f, 0.0f), true);
            {
                ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "NavMesh Volume & Baking");
                ECS::NavMeshVolumeComponent *vol = nullptr;
                w.each<ECS::NavMeshVolumeComponent>([&](ECS::Entity, ECS::NavMeshVolumeComponent &v) {
                    if (!vol) vol = &v;
                });
                if (vol)
                {
                    ImGui::Checkbox("Debug Draw NavMesh", &vol->debug_draw);
                    ImGui::SameLine();
                    ImGui::Checkbox("Auto Bake", &vol->auto_bake);
                    bool changed = false;
                    changed |= ImGui::DragFloat("Cell Size", &vol->settings.cell_size, 0.02f, 0.15f, 2.0f, "%.2fm");
                    changed |= ImGui::DragFloat("Agent Radius", &vol->settings.agent_radius, 0.02f, 0.1f, 2.0f, "%.2fm");
                    changed |= ImGui::DragFloat("Max Slope", &vol->settings.max_slope_degrees, 1.0f, 10.0f, 75.0f, "%.0f deg");
                    if (changed) vol->dirty = true;
                    if (vol->nav_mesh && vol->nav_mesh->valid())
                    {
                        const auto &st = vol->nav_mesh->stats();
                        ImGui::Text("Grid: %dx%d | Walkable: %u | Carved: %u | Obstacles: %u",
                                    st.width, st.depth, st.walkable_cells, st.carved_cells, st.active_obstacles);
                    }
                }
                else
                {
                    ImGui::TextDisabled("No NavMeshVolume in scene (fallback auto-bake active).");
                }
                if (ImGui::Button("Re-Bake Now") && engine_->hasNavigation())
                    engine_->navigation().bakeNavMesh(w);
            }
            ImGui::EndChild();

            ImGui::SameLine();
            ImGui::BeginChild("##nav_right", ImVec2(0.0f, 0.0f), true);
            {
                ImGui::TextColored(Theme::vec4(Theme::kSuccess), "Agent Pathing & Dynamic Obstacles");
                if (entity.valid())
                {
                    if (auto *ag = w.getComponent<ECS::NavAgentComponent>(entity))
                    {
                        ImGui::Checkbox("Debug Path", &ag->debug_draw);
                        ImGui::SameLine();
                        ImGui::Checkbox("Avoidance", &ag->avoidance_enabled);
                        ImGui::SameLine();
                        ImGui::Checkbox("Sync Anim", &ag->sync_animation_speed);
                        ImGui::SetNextItemWidth(160.0f);
                        ImGui::DragFloat3("Goal", &test_goal_.x, 0.1f);
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Go") && engine_->hasNavigation())
                            engine_->navigation().setAgentTarget(w, entity, test_goal_);
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Stop") && engine_->hasNavigation())
                            engine_->navigation().stopAgent(w, entity);
                        ImGui::TextDisabled("Waypoints: %zu | Remaining: %.2fm | Speed: %.2f m/s",
                                            ag->path.size(), ag->remaining_distance,
                                            std::hypot(ag->velocity.x, ag->velocity.z));
                    }
                }
                ImGui::Separator();
                ImGui::TextDisabled("Dynamic Obstacles (toggle carve live):");
                w.each<ECS::NavObstacleComponent>([&](ECS::Entity oe, ECS::NavObstacleComponent &obs) {
                    const std::string nm = w.entityName(oe);
                    ImGui::Checkbox((nm + " [Carve]##obs_" + std::to_string(oe.id)).c_str(), &obs.carve);
                });
            }
            ImGui::EndChild();
        }
    } // namespace Editor
} // namespace Genesis
