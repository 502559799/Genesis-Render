#include "demo_app.hpp"

#include "animation/animation_io.hpp"
#include "animation/animation_system.hpp"
#include "animation/ragdoll.hpp"
#include "animation/skeleton.hpp"
#include "particles/particle_system.hpp"
#include "resource/resource_types.hpp"

#include "imgui.h"

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace Demo
{
    namespace
    {
        const char *channelName(Animation::Channel channel)
        {
            switch (channel)
            {
            case Animation::Channel::Position: return "position";
            case Animation::Channel::Rotation: return "rotation";
            case Animation::Channel::Scale: return "scale";
            case Animation::Channel::Value: return "value";
            case Animation::Channel::Method: return "method";
            }
            return "?";
        }

        bool writeText(const std::string &path, const std::string &text, std::string &error)
        {
            try
            {
                const std::filesystem::path file(path);
                if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path());
                std::ofstream stream(file, std::ios::binary | std::ios::trunc);
                stream << text;
                return stream.good();
            }
            catch (const std::exception &ex) { error = ex.what(); return false; }
        }
    }

    void DemoApp::animationAction(const std::string &action)
    {
        if (!engine.world().isAlive(anim3d_character_)) return;
        Animation::AnimationPlayer *player = engine.animation().player(engine.world(), anim3d_character_);
        Animation::AnimationStateMachine *machine = engine.animation().stateMachine(engine.world(), anim3d_character_);
        auto *tree = engine.world().getComponent<ECS::AnimationTreeComponent>(anim3d_character_);
        if (action == "pause")
        {
            if (player) player->pause(true);
            if (tree) tree->tree.active = false;
        }
        else if (action == "resume")
        {
            if (player) player->pause(false);
            if (tree) tree->tree.active = animation_use_tree_;
        }
        else if (action == "stop")
        {
            animation_use_tree_ = false;
            if (tree) tree->tree.active = false;
            if (player) player->stop();
        }
        else if (action == "idle" || action == "walk" || action == "run")
        {
            animation_use_tree_ = true;
            if (tree) tree->tree.active = true;
            if (machine) machine->travel(action == "idle" ? "Idle" : action == "walk" ? "Walk" : "Run");
            else if (player) player->crossFade(action == "idle" ? "Idle" : action == "walk" ? "Walk" : "Run", animation_crossfade_seconds_);
        }
        else if (action == "wave" || action == "death")
        {
            animation_use_tree_ = true;
            if (tree) tree->tree.active = true;
            if (machine) machine->trigger(action);
            else if (player) player->crossFade(action == "wave" ? "Wave" : "Death", animation_crossfade_seconds_);
        }
        else if (action == "ragdoll_on") Animation::RagdollActivationSystem::setActive(engine.world(), anim3d_character_, true);
        else if (action == "ragdoll_off" || action == "recover") Animation::RagdollActivationSystem::setActive(engine.world(), anim3d_character_, false);
        else if (action == "impulse") Animation::RagdollActivationSystem::applyImpulse(engine.world(), anim3d_character_, Math::Vec3(1.5f, 4.0f, 2.0f));
    }

    bool DemoApp::editAnimationKeyTime(int track_index, int key_index, float new_time)
    {
        auto *component = engine.world().getComponent<ECS::AnimationPlayerComponent>(anim3d_character_);
        if (!component || !component->library) return false;
        const std::vector<std::string> clips = component->library->names();
        if (animation_clip_index_ < 0 || (size_t)animation_clip_index_ >= clips.size()) return false;
        auto clip = component->library->findMutable(clips[(size_t)animation_clip_index_]);
        if (!clip || track_index < 0 || (size_t)track_index >= clip->tracks.size()) return false;
        auto &track = clip->tracks[(size_t)track_index];
        if (key_index < 0 || (size_t)key_index >= track.keys.size()) return false;
        Animation::Keyframe moved = track.keys[(size_t)key_index];
        moved.time = Math::clampf(new_time, 0.0f, clip->duration);
        track.keys.erase(track.keys.begin() + key_index);
        track.addKey(moved);
        animation_key_index_ = (int)(std::lower_bound(track.keys.begin(), track.keys.end(), moved.time,
            [](const Animation::Keyframe &k, float t) { return k.time < t; }) - track.keys.begin());
        clip->sort();
        return true;
    }

    void DemoApp::drawAnimation3DPanel()
    {
        ImGui::SetNextWindowPos(ImVec2(820, 30), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(450, 680), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("Animation / Skeleton / Ragdoll editor", &show_animation3d_)) { ImGui::End(); return; }
        if (!engine.world().isAlive(anim3d_character_))
        {
            ImGui::TextWrapped("Open Scene -> Animation3D to use this editor.");
            ImGui::End();
            return;
        }
        auto *component = engine.world().getComponent<ECS::AnimationPlayerComponent>(anim3d_character_);
        if (!component || !component->library) { ImGui::Text("No AnimationPlayer library"); ImGui::End(); return; }
        Animation::AnimationPlayer &player = component->player;
        const std::vector<std::string> clips = component->library->names();
        animation_clip_index_ = std::max(0, std::min(animation_clip_index_, (int)clips.size() - 1));
        if (!clips.empty() && ImGui::BeginCombo("clip", clips[(size_t)animation_clip_index_].c_str()))
        {
            for (size_t i = 0; i < clips.size(); ++i)
                if (ImGui::Selectable(clips[i].c_str(), (int)i == animation_clip_index_)) animation_clip_index_ = (int)i;
            ImGui::EndCombo();
        }
        auto clip = clips.empty() ? nullptr : component->library->findMutable(clips[(size_t)animation_clip_index_]);
        if (ImGui::Button("Pause")) animationAction("pause");
        ImGui::SameLine(); if (ImGui::Button("Resume")) animationAction("resume");
        ImGui::SameLine(); if (ImGui::Button("Stop")) animationAction("stop");
        ImGui::SameLine();
        if (ImGui::Button("Play clip") && clip)
        {
            animation_use_tree_ = false;
            if (auto *tree = engine.world().getComponent<ECS::AnimationTreeComponent>(anim3d_character_)) tree->tree.active = false;
            player.crossFade(clip->name, animation_crossfade_seconds_);
        }
        if (clip)
        {
            float time = player.currentTime();
            if (ImGui::SliderFloat("timeline (seconds)", &time, 0.0f, std::max(0.001f, clip->duration)) && !animation_use_tree_) player.seek(time);
            ImGui::Text("duration %.3f | playing %s @ %.3f", clip->duration, player.currentClip().c_str(), player.currentTime());
        }
        float speed = player.speed();
        if (ImGui::DragFloat("speed", &speed, 0.01f, -4.0f, 4.0f)) player.setSpeed(speed);
        ImGui::DragFloat("crossfade seconds", &animation_crossfade_seconds_, 0.01f, 0.0f, 2.0f);
        ImGui::Checkbox("AnimationTree enabled", &animation_use_tree_);
        if (auto *tree = engine.world().getComponent<ECS::AnimationTreeComponent>(anim3d_character_)) tree->tree.active = animation_use_tree_;

        if (ImGui::CollapsingHeader("State machine / blending", ImGuiTreeNodeFlags_DefaultOpen))
        {
            auto *machine = engine.animation().stateMachine(engine.world(), anim3d_character_);
            if (machine)
            {
                ImGui::Text("state: %s", machine->currentState().c_str());
                if (machine->transitioning()) ImGui::Text("from %s | blend %.2f", machine->previousState().c_str(), machine->transitionWeight());
                if (ImGui::Button("Idle")) animationAction("idle");
                ImGui::SameLine(); if (ImGui::Button("Walk")) animationAction("walk");
                ImGui::SameLine(); if (ImGui::Button("Run")) animationAction("run");
                ImGui::SameLine(); if (ImGui::Button("Wave trigger")) animationAction("wave");
                ImGui::SameLine(); if (ImGui::Button("Death trigger")) animationAction("death");
                ImGui::SliderFloat("upper-body Add2 weight", &animation_additive_weight_, 0.0f, 1.0f);
            }
            auto *second_tree = engine.world().getComponent<ECS::AnimationTreeComponent>(anim3d_second_);
            if (second_tree)
            {
                if (auto *blend = dynamic_cast<Animation::Blend2Node *>(second_tree->tree.root.get()))
                    ImGui::SliderFloat("character B Idle/Walk Blend2", &blend->weight, 0.0f, 1.0f);
                else if (auto *bs = dynamic_cast<Animation::BlendSpace1DNode *>(second_tree->tree.root.get()))
                {
                    float speed_param = second_tree->tree.getParameter(bs->parameter, bs->position);
                    if (ImGui::SliderFloat("character B BlendSpace1D speed", &speed_param, 0.0f, 1.0f))
                    {
                        bs->position = speed_param;
                        if (!bs->parameter.empty()) second_tree->tree.setParameter(bs->parameter, speed_param);
                    }
                }
            }
        }

        if (clip && ImGui::CollapsingHeader("Tracks / keyframes", ImGuiTreeNodeFlags_DefaultOpen))
        {
            animation_track_index_ = std::max(0, std::min(animation_track_index_, (int)clip->tracks.size() - 1));
            if (ImGui::Button("Add position track"))
            {
                Animation::AnimationTrack track; track.node_index = 0; track.channel = Animation::Channel::Position;
                track.addKey({std::max(0.0f, player.currentTime()), Math::Vec3(0.0f)});
                clip->tracks.push_back(track); animation_track_index_ = (int)clip->tracks.size() - 1; animation_key_index_ = 0;
            }
            if (!clip->tracks.empty())
            {
                auto &track = clip->tracks[(size_t)animation_track_index_];
                std::string track_label = std::to_string(animation_track_index_) + ": " + channelName(track.channel) + " / node " + std::to_string(track.node_index);
                if (ImGui::BeginCombo("track", track_label.c_str()))
                {
                    for (size_t i = 0; i < clip->tracks.size(); ++i)
                    {
                        std::string label = std::to_string(i) + ": " + channelName(clip->tracks[i].channel) + " / node " + std::to_string(clip->tracks[i].node_index);
                        if (ImGui::Selectable(label.c_str(), (int)i == animation_track_index_)) { animation_track_index_ = (int)i; animation_key_index_ = 0; }
                    }
                    ImGui::EndCombo();
                }
                ImGui::DragInt("target node (-1 = entity)", &track.node_index, 1, -1, 255);
                int interpolation = (int)track.interpolation;
                if (ImGui::Combo("interpolation", &interpolation, "Nearest\0Linear\0Cubic\0")) track.interpolation = (Animation::Interpolation)interpolation;
                animation_key_index_ = std::max(0, std::min(animation_key_index_, (int)track.keys.size() - 1));
                if (ImGui::Button("Add key"))
                {
                    Animation::Keyframe key; key.time = std::max(0.0f, player.currentTime());
                    if (track.channel == Animation::Channel::Position || track.channel == Animation::Channel::Scale) key.value = Math::Vec3(track.channel == Animation::Channel::Scale ? 1.0f : 0.0f);
                    else if (track.channel == Animation::Channel::Rotation) key.value = Math::Quat::identity();
                    else key.value = 0.0f;
                    track.addKey(key); animation_key_index_ = (int)(std::lower_bound(track.keys.begin(), track.keys.end(), key.time,
                        [](const Animation::Keyframe &k, float t) { return k.time < t; }) - track.keys.begin());
                }
                ImGui::SameLine();
                if (ImGui::Button("Capture pose key"))
                {
                    Animation::Keyframe key;
                    key.time = std::max(0.0f, player.currentTime());
                    const auto *skeleton = engine.world().getComponent<ECS::SkeletonComponent>(anim3d_character_);
                    if (skeleton && track.node_index >= 0 && (size_t)track.node_index < skeleton->local_poses.size())
                    {
                        const auto &pose = skeleton->local_poses[(size_t)track.node_index];
                        if (track.channel == Animation::Channel::Position) key.value = pose.position;
                        else if (track.channel == Animation::Channel::Rotation) key.value = pose.rotation;
                        else if (track.channel == Animation::Channel::Scale) key.value = pose.scale;
                        else key.value = 0.0f;
                    }
                    else if (track.channel == Animation::Channel::Position || track.channel == Animation::Channel::Scale)
                        key.value = Math::Vec3(track.channel == Animation::Channel::Scale ? 1.0f : 0.0f);
                    else if (track.channel == Animation::Channel::Rotation)
                        key.value = Math::Quat::identity();
                    track.addKey(key);
                    animation_key_index_ = (int)(std::lower_bound(track.keys.begin(), track.keys.end(), key.time,
                        [](const Animation::Keyframe &k, float t) { return k.time < t; }) - track.keys.begin());
                }
                ImGui::SameLine();
                if (ImGui::Button("Auto tangents")) track.computeAutoTangents();
                ImGui::SameLine();
                if (ImGui::Button("Delete key") && !track.keys.empty())
                {
                    track.keys.erase(track.keys.begin() + animation_key_index_);
                    animation_key_index_ = std::max(0, std::min(animation_key_index_, (int)track.keys.size() - 1));
                }
                {
                    const ImVec2 tl_min = ImGui::GetCursorScreenPos();
                    const float tl_w = std::max(120.0f, ImGui::GetContentRegionAvail().x);
                    const float tl_h = 22.0f;
                    ImDrawList *dl = ImGui::GetWindowDrawList();
                    dl->AddRectFilled(tl_min, ImVec2(tl_min.x + tl_w, tl_min.y + tl_h), IM_COL32(34, 38, 46, 255), 3.0f);
                    dl->AddRect(tl_min, ImVec2(tl_min.x + tl_w, tl_min.y + tl_h), IM_COL32(80, 90, 110, 255), 3.0f);
                    const float dur = std::max(0.001f, clip->duration);
                    for (size_t i = 0; i < track.keys.size(); ++i)
                    {
                        const float x = tl_min.x + Math::saturate(track.keys[i].time / dur) * tl_w;
                        const float y = tl_min.y + tl_h * 0.5f;
                        const ImU32 col = ((int)i == animation_key_index_) ? IM_COL32(255, 200, 70, 255) : IM_COL32(120, 200, 255, 220);
                        dl->AddQuadFilled(ImVec2(x, y - 5), ImVec2(x + 5, y), ImVec2(x, y + 5), ImVec2(x - 5, y), col);
                    }
                    const float play_x = tl_min.x + Math::saturate(clip->resolveTime(player.currentTime()) / dur) * tl_w;
                    dl->AddLine(ImVec2(play_x, tl_min.y), ImVec2(play_x, tl_min.y + tl_h), IM_COL32(255, 90, 90, 255), 2.0f);
                    ImGui::InvisibleButton("key_dopesheet", ImVec2(tl_w, tl_h));
                }
                if (!track.keys.empty())
                {
                    auto &key = track.keys[(size_t)animation_key_index_];
                    if (ImGui::BeginListBox("keys", ImVec2(0, 75)))
                    {
                        for (size_t i = 0; i < track.keys.size(); ++i)
                        {
                            char label[64]; std::snprintf(label, sizeof(label), "%zu  t=%.3f", i, track.keys[i].time);
                            if (ImGui::Selectable(label, (int)i == animation_key_index_)) animation_key_index_ = (int)i;
                        }
                        ImGui::EndListBox();
                    }
                    float key_time = key.time;
                    if (ImGui::DragFloat("key time", &key_time, 0.01f, 0.0f, clip->duration))
                        editAnimationKeyTime(animation_track_index_, animation_key_index_, key_time);
                    if (auto *v = std::get_if<Math::Vec3>(&key.value)) ImGui::DragFloat3("value XYZ", &v->x, 0.01f);
                    else if (auto *q = std::get_if<Math::Quat>(&key.value))
                    {
                        float values[4] = {q->x, q->y, q->z, q->w};
                        if (ImGui::DragFloat4("quat XYZW", values, 0.01f)) { *q = Math::Quat(values[0], values[1], values[2], values[3]).normalized(); }
                    }
                    else if (auto *v = std::get_if<float>(&key.value)) ImGui::DragFloat("value", v, 0.01f);
                }
            }
            ImGui::InputText("animation JSON path", animation_io_path_, sizeof(animation_io_path_));
            if (ImGui::Button("Save clip"))
            {
                std::string error; animation_editor_status_ = Animation::saveClip(animation_io_path_, *clip, &error) ? "Clip saved" : error;
            }
            ImGui::SameLine();
            if (ImGui::Button("Load clip"))
            {
                std::shared_ptr<Animation::AnimationClip> loaded; std::string error;
                if (Animation::loadClip(animation_io_path_, loaded, &error))
                {
                    component->library->remove(loaded->name); component->library->add(loaded, &error);
                    animation_editor_status_ = "Clip loaded into library";
                }
                else animation_editor_status_ = error;
            }
            if (auto *tree = engine.world().getComponent<ECS::AnimationTreeComponent>(anim3d_character_))
            {
                if (ImGui::Button("Save tree")) { std::string error; animation_editor_status_ = Animation::saveTree(animation_io_path_, tree->tree, &error) ? "Tree saved" : error; }
                ImGui::SameLine();
                if (ImGui::Button("Load tree"))
                {
                    std::string error; Animation::AnimationTree loaded;
                    if (Animation::loadTree(animation_io_path_, loaded, &error))
                    {
                        loaded.setLibrary(component->library.get()); tree->tree = loaded; animation_use_tree_ = true;
                        animation_editor_status_ = "Tree loaded";
                    }
                    else animation_editor_status_ = error;
                }
            }
        }

        if (ImGui::CollapsingHeader("Skeleton / ragdoll", ImGuiTreeNodeFlags_DefaultOpen))
        {
            auto *skeleton = engine.world().getComponent<ECS::SkeletonComponent>(anim3d_character_);
            auto *ragdoll = engine.world().getComponent<ECS::RagdollComponent>(anim3d_character_);
            if (skeleton)
            {
                ImGui::Checkbox("bone debug lines", &skeleton->show_bones);
                ImGui::SameLine(); ImGui::Checkbox("dynamic bounds", &skeleton->show_bounds);
                static int bone = 1;
                bone = std::max(0, std::min(bone, (int)skeleton->local_poses.size() - 1));
                if (ImGui::BeginCombo("bone", skeleton->model->nodes[(size_t)bone].name.c_str()))
                {
                    for (size_t i = 0; i < skeleton->local_poses.size(); ++i)
                        if (ImGui::Selectable(skeleton->model->nodes[i].name.c_str(), bone == (int)i)) bone = (int)i;
                    ImGui::EndCombo();
                }
                auto &pose = skeleton->local_poses[(size_t)bone];
                ImGui::DragFloat3("bone local position", &pose.position.x, 0.01f);
                float rotation[4] = {pose.rotation.x, pose.rotation.y, pose.rotation.z, pose.rotation.w};
                if (ImGui::DragFloat4("bone local quat", rotation, 0.01f)) pose.rotation = Math::Quat(rotation[0], rotation[1], rotation[2], rotation[3]).normalized();
                ImGui::DragFloat3("bone local scale", &pose.scale.x, 0.01f, 0.01f, 10.0f);
            }
            if (ragdoll)
            {
                bool active = ragdoll->active;
                if (ImGui::Checkbox("ragdoll active", &active)) animationAction(active ? "ragdoll_on" : "ragdoll_off");
                ImGui::Text("physics bodies: %s", ragdoll->initialized ? "active" : "inactive");
                int root = ragdoll->root_node < 0 ? 0 : 1;
                if (ImGui::Combo("simulation region", &root, "Whole skeleton\0Right arm subtree\0"))
                {
                    ragdoll->root_node = -1;
                    if (root == 1 && skeleton)
                        for (size_t i = 0; i < skeleton->model->nodes.size(); ++i)
                            if (skeleton->model->nodes[i].name == "UpperArm.R") ragdoll->root_node = (int32_t)i;
                }
                ImGui::DragFloat("swing limit", &ragdoll->swing_limit_degrees, 1.0f, 0.0f, 179.0f);
                ImGui::DragFloat("twist limit", &ragdoll->twist_limit_degrees, 1.0f, 0.0f, 179.0f);
                if (ImGui::Button("Apply impulse")) animationAction("impulse");
                ImGui::SameLine(); if (ImGui::Button("Recover animation")) animationAction("recover");
            }
        }
        if (!animation_editor_status_.empty()) ImGui::TextWrapped("%s", animation_editor_status_.c_str());
        ImGui::End();
    }

    void DemoApp::particleAction(const std::string &action)
    {
        ECS::Entity entities[] = {particle_fountain_, particle_burst_, particle_local_, particle_world_};
        if (action == "restart_all")
        {
            for (ECS::Entity entity : entities) if (entity.valid()) engine.particles().restart(engine.world(), entity);
        }
        else if (action == "restart" && entities[particle_selected_].valid()) engine.particles().restart(engine.world(), entities[particle_selected_]);
        else if (action == "burst" && entities[particle_selected_].valid()) engine.particles().burst(engine.world(), entities[particle_selected_], 64);
    }

    void DemoApp::drawParticlePanel()
    {
        ImGui::SetNextWindowPos(ImVec2(810, 30), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(460, 680), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("3D Particle editor", &show_particles_)) { ImGui::End(); return; }
        ECS::Entity entities[] = {particle_fountain_, particle_burst_, particle_local_, particle_world_};
        const char *names[] = {"Fountain / additive", "One-shot burst", "Moving local emitter", "World-space ring"};
        particle_selected_ = std::max(0, std::min(3, particle_selected_));
        if (!entities[particle_selected_].valid())
        {
            ImGui::TextWrapped("Open Scene -> Particles to use this editor.");
            ImGui::End();
            return;
        }
        ImGui::Combo("emitter", &particle_selected_, names, 4);
        auto *emitter = engine.world().getComponent<ECS::ParticleEmitterComponent>(entities[particle_selected_]);
        if (!emitter) { ImGui::End(); return; }
        if (ImGui::Button("Restart")) particleAction("restart");
        ImGui::SameLine(); if (ImGui::Button("Restart all")) particleAction("restart_all");
        ImGui::SameLine(); if (ImGui::Button("Burst x64")) particleAction("burst");
        {
            ImGui::Text("Presets:");
            const Particles::ParticlePreset kPresets[] = {
                Particles::ParticlePreset::Fountain, Particles::ParticlePreset::Fire,
                Particles::ParticlePreset::Smoke,    Particles::ParticlePreset::Sparks,
                Particles::ParticlePreset::Snow,     Particles::ParticlePreset::Magic};
            for (size_t pi = 0; pi < 6; ++pi)
            {
                if (pi > 0) ImGui::SameLine();
                if (ImGui::SmallButton(Particles::particlePresetName(kPresets[pi])))
                {
                    Particles::applyPreset(*emitter, kPresets[pi]);
                    engine.particles().restart(engine.world(), entities[particle_selected_]);
                }
            }
        }
        ImGui::Checkbox("enabled", &emitter->enabled);
        ImGui::SameLine(); ImGui::Checkbox("emitting", &emitter->emitting);
        ImGui::SameLine(); ImGui::Checkbox("one shot", &emitter->one_shot);
        int capacity = (int)emitter->capacity;
        if (ImGui::DragInt("capacity", &capacity, 1, 1, 100000)) emitter->capacity = (uint32_t)capacity;
        ImGui::DragFloat("emission rate", &emitter->emission_rate, 1.0f, 0.0f, 5000.0f);
        ImGui::DragFloatRange2("lifetime min/max", &emitter->lifetime_min, &emitter->lifetime_max, 0.01f, 0.01f, 30.0f);
        ImGui::DragFloatRange2("speed min/max", &emitter->speed_min, &emitter->speed_max, 0.01f, 0.0f, 50.0f);
        ImGui::DragFloat3("direction", &emitter->direction.x, 0.01f, -1.0f, 1.0f);
        ImGui::DragFloat("spread degrees", &emitter->spread, 1.0f, 0.0f, 180.0f);
        ImGui::DragFloat3("gravity", &emitter->gravity.x, 0.01f, -30.0f, 30.0f);
        ImGui::DragFloat("damping", &emitter->damping, 0.01f, 0.0f, 10.0f);
        ImGui::DragFloat("turbulence", &emitter->turbulence, 0.02f, 0.0f, 20.0f);
        ImGui::DragFloat("turbulence freq", &emitter->turbulence_frequency, 0.02f, 0.05f, 20.0f);
        ImGui::DragFloat("angular velocity", &emitter->angular_velocity, 0.01f, -20.0f, 20.0f);
        int shape = (int)emitter->shape;
        if (ImGui::Combo("emission shape", &shape, "Point\0Sphere\0Sphere surface\0Box\0Cone\0Ring\0")) emitter->shape = (ECS::EmissionShape)shape;
        ImGui::DragFloat3("box half extents", &emitter->shape_extents.x, 0.01f, 0.0f, 20.0f);
        ImGui::DragFloat("shape radius", &emitter->shape_radius, 0.01f, 0.0f, 20.0f);
        ImGui::DragFloat("cone angle", &emitter->shape_angle, 1.0f, 0.0f, 179.0f);
        ImGui::Checkbox("local coordinates (follow emitter)", &emitter->local_coords);
        int seed = (int)emitter->seed;
        if (ImGui::DragInt("fixed seed", &seed, 1, 1, 1000000)) emitter->seed = (uint32_t)seed;
        ImGui::DragFloat("fixed FPS", &emitter->fixed_fps, 1.0f, 1.0f, 240.0f);
        ImGui::DragFloat("prewarm seconds", &emitter->prewarm, 0.05f, 0.0f, 20.0f);
        ImGui::DragFloat("base size", &emitter->base_size, 0.005f, 0.0f, 10.0f);
        char texture_path[512];
        std::snprintf(texture_path, sizeof(texture_path), "%s", emitter->texture.c_str());
        if (ImGui::InputText("texture path", texture_path, sizeof(texture_path))) emitter->texture = texture_path;
        bool additive = emitter->blend_mode == ECS::BlendMode::Additive || emitter->additive;
        if (ImGui::Checkbox("additive blending", &additive)) { emitter->additive = additive; emitter->blend_mode = additive ? ECS::BlendMode::Additive : ECS::BlendMode::Alpha; }

        if (ImGui::CollapsingHeader("Color gradient / size curve", ImGuiTreeNodeFlags_DefaultOpen))
        {
            for (size_t i = 0; i < emitter->color_gradient.size(); ++i)
            {
                ImGui::PushID((int)i);
                auto &stop = emitter->color_gradient[i];
                ImGui::SliderFloat("t", &stop.time, 0.0f, 1.0f);
                ImGui::SameLine(); ImGui::ColorEdit4("color", &stop.color.r);
                const bool remove_stop = ImGui::Button("remove") && emitter->color_gradient.size() > 1;
                ImGui::PopID();
                if (remove_stop)
                {
                    emitter->color_gradient.erase(emitter->color_gradient.begin() + i);
                    break;
                }
            }
            if (ImGui::Button("Add color stop")) emitter->color_gradient.push_back({1.0f, Math::Color::white()});
            for (size_t i = 0; i < emitter->size_curve.size(); ++i)
            {
                ImGui::PushID(1000 + (int)i);
                auto &stop = emitter->size_curve[i];
                ImGui::SliderFloat("t", &stop.time, 0.0f, 1.0f);
                ImGui::SameLine(); ImGui::DragFloat("size", &stop.size, 0.01f, 0.0f, 10.0f);
                ImGui::PopID();
            }
            if (ImGui::Button("Add size stop")) emitter->size_curve.push_back({1.0f, 0.0f});
        }
        if (ImGui::CollapsingHeader("Collision / statistics", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::Checkbox("collision enabled", &emitter->collision_enabled);
            ImGui::DragFloat("collision radius", &emitter->collision_radius, 0.005f, 0.0f, 2.0f);
            ImGui::DragFloat("bounce", &emitter->bounce, 0.01f, 0.0f, 1.0f);
            ImGui::DragFloat("friction", &emitter->friction, 0.01f, 0.0f, 1.0f);
            ImGui::Checkbox("kill on collision", &emitter->kill_on_collision);
            ImGui::Text("alive %u / %u | emitted %llu | expired %llu", emitter->alive_count, emitter->capacity,
                        (unsigned long long)emitter->emitted, (unsigned long long)emitter->expired);
            ImGui::Text("collisions %llu | dropped %llu | fixed steps %llu", (unsigned long long)emitter->collisions,
                        (unsigned long long)emitter->dropped, (unsigned long long)emitter->fixed_steps);
            ImGui::Text("drawn %u particles in %u batches", engine.render().stats().particles, engine.render().stats().particle_batches);
            ImGui::Text("one-shot finished: %s", engine.particles().finished(engine.world(), entities[particle_selected_]) ? "yes" : "no");
        }
        if (ImGui::CollapsingHeader("Timed bursts"))
        {
            for (size_t i = 0; i < emitter->bursts.size(); ++i)
            {
                ImGui::PushID(2000 + (int)i);
                auto &burst = emitter->bursts[i];
                ImGui::DragFloat("time", &burst.time, 0.01f, 0.0f, 120.0f);
                int count = (int)burst.count;
                if (ImGui::DragInt("count", &count, 1, 0, 100000)) burst.count = (uint32_t)count;
                int cycles = (int)burst.cycles;
                if (ImGui::DragInt("cycles (0 = infinite)", &cycles, 1, 0, 10000)) burst.cycles = (uint32_t)cycles;
                ImGui::DragFloat("interval", &burst.interval, 0.01f, 0.001f, 120.0f);
                const bool remove_burst = ImGui::Button("remove burst");
                ImGui::PopID();
                if (remove_burst)
                {
                    emitter->bursts.erase(emitter->bursts.begin() + i);
                    break;
                }
            }
            if (ImGui::Button("Add timed burst")) emitter->bursts.push_back({0.0f, 32, 1, 1.0f});
        }
        ImGui::InputText("particle JSON path", particle_io_path_, sizeof(particle_io_path_));
        if (ImGui::Button("Save emitter"))
        {
            std::string error;
            particle_editor_status_ = writeText(particle_io_path_, Particles::saveEmitterConfig(*emitter), error) ? "Emitter config saved" : error;
        }
        ImGui::SameLine();
        if (ImGui::Button("Load emitter"))
        {
            std::string text, error;
            if (ResourceIO::readFileText(particle_io_path_, text) && Particles::loadEmitterConfig(text, *emitter, &error)) particle_editor_status_ = "Emitter config loaded; restart to replay";
            else particle_editor_status_ = error.empty() ? "Cannot read emitter config" : error;
        }
        if (!particle_editor_status_.empty()) ImGui::TextWrapped("%s", particle_editor_status_.c_str());
        ImGui::End();
    }
} // namespace Demo
