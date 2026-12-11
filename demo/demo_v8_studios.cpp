/*
 * Genesis Render - V8 Interactive Studios:
 *   1. AI Native Scene Studio (LLM + pluggable external 3D providers -> .scene.json -> live render)
 *   2. Visual Pipeline Graph Studio (Drag-and-drop node graph editor -> live GPU DAG)
 */
#include "demo_app.hpp"

#include "animation/animation_system.hpp"
#include "animation/skeleton.hpp"
#include "foundation_layer/file.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "particles/particle_system.hpp"
#include "renderer/render_system.hpp"
#include "resource/procedural_mesh.hpp"
#include "resource/resource_types.hpp"
#include "scene/scene_loader.hpp"
#include "ui/ui_system.hpp"

#include "imgui.h"
#include <json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <filesystem>

namespace Demo
{
    namespace
    {
        struct PromptPreset
        {
            const char *label;
            const char *prompt;
        };

        static const PromptPreset kAiPromptPresets[] = {
            {"Cyber Hypercar",
             "Cyberpunk neon hypercar showroom with Bugatti centerpiece, floating cyan energy torus, gold and chrome spheres, and rising fire sparks"},
            {"Jade & Gold Temple",
             "Ancient golden temple courtyard at sunset with glowing emerald subsurface jade orb, gold pillars, warm sunlight shadows, and magic particles"},
            {"EVA Mecha Hangar",
             "Sci-fi mecha hangar featuring EVA unit centerpiece, dramatic cool blue and amber rim lights, metallic floor, and welding spark particles"},
            {"Aurora Ice Sanctuary",
             "Arctic aurora sanctuary at night with crystal reflective ice monoliths, floating glowing rings, subsurface ice spheres, and gentle snow"},
            {"GTR Street Night",
             "Midnight neon street showcase with GTR sports car, wet mirror asphalt floor, magenta and cyan neon lights, and drifting smoke"},
            {"Humanoid Stage",
             "Futuristic performance stage with animated humanoid character, velvet and metallic pedestals, spotlights, and magical floating embers"},
        };

        std::string readTextHelper(const std::string &path)
        {
            std::vector<uint8_t> bytes;
            if (!ResourceIO::readFile(path, bytes) || bytes.empty()) return {};
            return std::string((const char *)bytes.data(), bytes.size());
        }

        ImU32 pinTypeColor(Render::GraphPinType type, float alpha = 1.0f)
        {
            const uint8_t a = (uint8_t)Math::clampf(alpha * 255.0f, 0.0f, 255.0f);
            switch (type)
            {
            case Render::GraphPinType::ShadowMap: return IM_COL32(186, 118, 255, a);
            case Render::GraphPinType::DepthBuffer: return IM_COL32(76, 208, 235, a);
            case Render::GraphPinType::HdrColor: return IM_COL32(255, 184, 72, a);
            case Render::GraphPinType::AmbientOcclusion: return IM_COL32(105, 230, 145, a);
            case Render::GraphPinType::BloomBuffer: return IM_COL32(255, 110, 195, a);
            case Render::GraphPinType::ColorImage: return IM_COL32(98, 175, 255, a);
            default: return IM_COL32(200, 200, 200, a);
            }
        }

        ImU32 specHeaderColor(const Render::GraphNodeSpec &spec, bool live, bool is_solo)
        {
            if (is_solo) return IM_COL32(220, 148, 28, 245);
            const uint8_t a = live ? 235 : 112;
            const uint8_t r = (uint8_t)Math::clampf(spec.header_color.r * 255.0f, 0.0f, 255.0f);
            const uint8_t g = (uint8_t)Math::clampf(spec.header_color.g * 255.0f, 0.0f, 255.0f);
            const uint8_t b = (uint8_t)Math::clampf(spec.header_color.b * 255.0f, 0.0f, 255.0f);
            return IM_COL32(r, g, b, a);
        }

        ImVec2 cubicBezierPoint(const ImVec2 &p0, const ImVec2 &p1, const ImVec2 &p2, const ImVec2 &p3, float t)
        {
            const float u = 1.0f - t;
            const float b0 = u * u * u;
            const float b1 = 3.0f * u * u * t;
            const float b2 = 3.0f * u * t * t;
            const float b3 = t * t * t;
            return ImVec2(b0 * p0.x + b1 * p1.x + b2 * p2.x + b3 * p3.x,
                          b0 * p0.y + b1 * p1.y + b2 * p2.y + b3 * p3.y);
        }
    } // namespace

    //======================================================================
    // 1. AI Native Scene Studio
    //======================================================================

    void DemoApp::refreshAiSavedScenes()
    {
        ai_saved_scenes_.clear();
        const std::string gen_dir = asset("scenes/ai_generated");
        std::error_code ec;
        std::filesystem::create_directories(gen_dir, ec);
        if (DIR *dir = opendir(gen_dir.c_str()))
        {
            while (dirent *ent = readdir(dir))
            {
                std::string n = ent->d_name;
                if (n.size() > 11 && n.rfind(".scene.json") == n.size() - 11)
                    ai_saved_scenes_.push_back(ResourceIO::joinPath(gen_dir, n));
            }
            closedir(dir);
            std::sort(ai_saved_scenes_.begin(), ai_saved_scenes_.end());
        }
    }

    bool DemoApp::loadGeneratedSceneAsset(const std::string &path, const std::string *json_override)
    {
        if (path.empty() && (!json_override || json_override->empty())) return false;

        engine.device()->waitIdle();
        resetWorld();
        scene_ = SceneKind::AiSceneStudio;
        show_ai_studio_ = true;

        Scene::LoadResult lr;
        if (!path.empty() && ResourceIO::fileExists(path))
        {
            lr = Scene::loadFromFile(engine, path, options.asset_dir);
            if (lr.ok)
            {
                ai_active_scene_path_ = path;
                ai_active_scene_json_ = readTextHelper(path);
            }
        }
        else if (json_override && !json_override->empty())
        {
            lr = Scene::loadFromText(engine, *json_override, options.asset_dir, "ai_generated_scene");
            if (lr.ok) ai_active_scene_json_ = *json_override;
        }

        if (!lr.ok)
        {
            ai_status_ = "Failed to load .scene.json: " + lr.error;
            GEN_LOG_WARN("[AI Studio] %s", ai_status_.c_str());
            buildMinimalRig();
            registerLabBuffers();
            return false;
        }

        camera_ = engine.world().findEntity("MainCamera");
        if (!engine.world().isAlive(camera_))
        {
            engine.world().each<ECS::CameraComponent>([&](ECS::Entity e, ECS::CameraComponent &)
            {
                if (!engine.world().isAlive(camera_)) camera_ = e;
            });
        }
        sun_ = engine.world().findEntity("Sun");
        warm_ = engine.world().findEntity("WarmLight");
        cool_ = engine.world().findEntity("CoolLight");

        // Ensure an interactive orbit controller is attached to the active camera.
        if (engine.world().isAlive(camera_) && !engine.world().hasComponent<ECS::CameraControllerComponent>(camera_))
        {
            auto *tc = engine.world().getComponent<ECS::TransformComponent>(camera_);
            ECS::CameraControllerComponent ctrl;
            ctrl.orbit_target = Math::Vec3(0.0f, 0.9f, 0.0f);
            if (tc)
            {
                const Math::Vec3 d = tc->position - ctrl.orbit_target;
                const float dist = Math::length(d);
                ctrl.orbit_distance = Math::clampf(dist, 2.5f, 35.0f);
                ctrl.orbit_yaw_degrees = std::atan2(d.x, d.z) * (180.0f / Math::PI);
                ctrl.orbit_pitch_degrees = Math::clampf(
                    std::asin(d.y / std::max(0.001f, dist)) * (180.0f / Math::PI), -80.0f, 80.0f);
            }
            engine.world().addComponent<ECS::CameraControllerComponent>(camera_, ctrl);
        }

        // Bake IBL if requested by the loaded scene asset.
        if (engine.render().settings().use_ibl)
        {
            std::string hdr = asset("textures/sky_equirect.hdr");
            Render::RenderSystem::IblBakeSettings ibl;
            ibl.cubemap_size = 128;
            ibl.irradiance_size = 32;
            ibl.prefiltered_size = 128;
            ibl.brdf_lut_size = 128;
            ibl.prefilter_samples = 64;
            if (ResourceIO::fileExists(hdr)) engine.render().bakeIBL(hdr, ibl);
            else engine.render().bakeProceduralIBL(ibl);
        }

        registerLabBuffers();
        refreshAiSavedScenes();
        ai_status_ = "Loaded scene asset: " + ResourceIO::pathFilename(ai_active_scene_path_) +
                     " (" + std::to_string(engine.world().entityCount()) + " entities, " +
                     std::to_string(engine.render().scene().materialCount()) + " materials)";
        return true;
    }

    bool DemoApp::submitAiScenePrompt(const std::string &prompt, bool force_sync)
    {
        if (prompt.empty()) return false;
        if (ai_generator_.isBusy())
        {
            if (!force_sync) return false;
            ai_generator_.waitIdle();
        }

        AI::LlmConfig &cfg = ai_generator_.client().config();
        if (ai_base_url_buf_[0] != '\0') cfg.base_url = ai_base_url_buf_;
        if (ai_model_buf_[0] != '\0') cfg.model = ai_model_buf_;
        ai_generator_.client().autoDiscover();

        AI::SceneGenerationRequest req;
        req.prompt = prompt;
        req.asset_root = options.asset_dir;
        req.output_dir = force_sync ? "/tmp/genesis_selftest_ai_scenes" : asset("scenes/ai_generated");
        req.generate_external_hero = (!force_sync && ai_use_external_3d_);
        req.external_3d_max_credits = ai_ext3d_max_credits_;
        if (ai_refine_current_ && !ai_active_scene_json_.empty())
            req.existing_scene_json = ai_active_scene_json_;

        if (ai_mode_index_ == 1) req.mode = AI::GenerationBackendMode::RemoteStrict;
        else if (ai_mode_index_ == 2) req.mode = AI::GenerationBackendMode::LocalSynthesizer;
        else req.mode = AI::GenerationBackendMode::Auto;

        // Include recent conversation turns for multi-turn context
        const size_t hist_start = ai_chat_history_.size() > 6 ? ai_chat_history_.size() - 6 : 0;
        for (size_t i = hist_start; i < ai_chat_history_.size(); ++i)
        {
            if (ai_chat_history_[i].role == "user" || ai_chat_history_[i].role == "assistant")
                req.chat_history.push_back({ai_chat_history_[i].role, ai_chat_history_[i].text});
        }

        AiChatEntry user_msg;
        user_msg.role = "user";
        user_msg.text = (ai_refine_current_ ? "[Refine] " : "") + prompt;
        ai_chat_history_.push_back(std::move(user_msg));
        ai_scroll_to_bottom_ = true;

        if (force_sync)
        {
            AI::SceneGenerationResult res = ai_generator_.generate(req);
            AiChatEntry bot_msg;
            bot_msg.role = "assistant";
            bot_msg.latency_ms = res.elapsed_ms;
            bot_msg.asset_path = res.saved_path;
            bot_msg.badge = res.model_used;
            if (res.ok)
            {
                bot_msg.text = res.summary + "\nSaved -> " + ResourceIO::pathFilename(res.saved_path);
                ai_chat_history_.push_back(std::move(bot_msg));
                return loadGeneratedSceneAsset(res.saved_path, &res.scene_json);
            }
            bot_msg.text = "Generation failed: " + res.error;
            ai_chat_history_.push_back(std::move(bot_msg));
            ai_status_ = bot_msg.text;
            return false;
        }

        ai_status_ = "Generating .scene.json via " +
                     std::string(ai_mode_index_ == 2 ? "Semantic Synthesizer..." : "Remote LLM...");
        return ai_generator_.startAsync(req);
    }

    void DemoApp::buildAiStudioScene()
    {
        if (!ai_initialized_config_)
        {
            ai_initialized_config_ = true;
            ai_generator_.client().autoDiscover();
            const AI::LlmConfig &cfg = ai_generator_.client().config();
            std::snprintf(ai_base_url_buf_, sizeof(ai_base_url_buf_), "%s", cfg.base_url.c_str());
            std::snprintf(ai_model_buf_, sizeof(ai_model_buf_), "%s", cfg.model.c_str());
            ai_use_external_3d_ = AI::External3DProvider::isConfigured();

            AiChatEntry welcome;
            welcome.role = "assistant";
            welcome.badge = cfg.api_key.empty() ? "Ready (Local Fallback)" : ("LLM Ready (" + cfg.model + ")");
            welcome.text =
                "Welcome to Genesis AI Native Scene Studio!\n"
                "Enter any 3D scene description in Chinese or English. Genesis invokes your configured "
                "OpenAI/Responses LLM gateway plus any optional local 3D asset provider "
                "(~/.config/genesis-render/providers.local.json) to build complete Schema v2 .scene.json "
                "assets and immediately render them.";
            ai_chat_history_.push_back(std::move(welcome));
        }

        refreshAiSavedScenes();

        // If launched with --ai-prompt: if it points to an existing .json asset on disk,
        // load it directly and populate chat bubbles; otherwise invoke AI generation.
        if (!options.ai_prompt.empty())
        {
            std::string p = options.ai_prompt;
            options.ai_prompt.clear();
            if (p.size() > 5 && p.substr(p.size() - 5) == ".json" && ResourceIO::fileExists(p))
            {
                std::string jtxt;
                ResourceIO::readFileText(p, jtxt);
                std::string sname = ResourceIO::pathFilename(p);
                std::string ssum = "Loaded generated scene asset from disk.";
                try
                {
                    nlohmann::json jd = nlohmann::json::parse(jtxt);
                    if (jd.contains("name") && jd["name"].is_string()) sname = jd["name"].get<std::string>();
                    if (jd.contains("summary") && jd["summary"].is_string()) ssum = jd["summary"].get<std::string>();
                }
                catch (...)
                {
                }
                AiChatEntry umsg;
                umsg.role = "user";
                umsg.badge = "Prompt";
                umsg.text = "请生成场景：" + sname;
                ai_chat_history_.push_back(std::move(umsg));

                if (loadGeneratedSceneAsset(p, &jtxt))
                {
                    AiChatEntry bmsg;
                    bmsg.role = "assistant";
                    bmsg.badge = "Remote LLM";
                    bmsg.asset_path = p;
                    bmsg.text = ssum + "\nAsset: " + ResourceIO::pathFilename(p);
                    ai_chat_history_.push_back(std::move(bmsg));
                    ai_scroll_to_bottom_ = true;
                    return;
                }
            }
            std::snprintf(ai_prompt_buf_, sizeof(ai_prompt_buf_), "%s", p.c_str());
            if (submitAiScenePrompt(p, /*force_sync=*/true)) return;
        }

        if (!ai_active_scene_path_.empty() && ResourceIO::fileExists(ai_active_scene_path_))
        {
            if (loadGeneratedSceneAsset(ai_active_scene_path_)) return;
        }

        // Prefer the pre-generated showcase asset if present on disk
        const std::string showcase_asset = asset("scenes/ai_generated/neon_bugatti_showroom.scene.json");
        if (ResourceIO::fileExists(showcase_asset))
        {
            if (ai_chat_history_.size() == 1)
            {
                AiChatEntry umsg;
                umsg.role = "user";
                umsg.badge = "Prompt";
                umsg.text = "创建一个赛博朋克霓虹超跑展厅，深色镜面地板停放布加迪超跑，配青色与洋红霓虹灯柱及悬浮光粒";
                ai_chat_history_.push_back(std::move(umsg));

                AiChatEntry bmsg;
                bmsg.role = "assistant";
                bmsg.badge = "AI Scene Architect";
                bmsg.asset_path = showcase_asset;
                bmsg.text = "已生成完整场景资产 `neon_bugatti_showroom.scene.json`（霓虹脉冲 · 布加迪展厅），并自动加载渲染。";
                ai_chat_history_.push_back(std::move(bmsg));
            }
            if (loadGeneratedSceneAsset(showcase_asset)) return;
        }

        // Generate the default studio showcase asset file on first visit so the scene
        // is genuinely backed by a real .scene.json asset on disk.
        const std::string default_asset = asset("scenes/ai_generated/ai_studio_default_showroom.scene.json");
        if (!ResourceIO::fileExists(default_asset))
        {
            const std::string json_text = AI::AiSceneGenerator::synthesizeSemanticSceneJson(
                kAiPromptPresets[0].prompt, options.asset_dir);
            std::error_code ec;
            std::filesystem::create_directories(asset("scenes/ai_generated"), ec);
            ResourceIO::writeFile(default_asset, json_text.data(), json_text.size());
        }
        loadGeneratedSceneAsset(default_asset);
    }

    void DemoApp::updateAiStudio(float dt)
    {
        (void)dt;
        AI::SceneGenerationResult res;
        if (ai_generator_.pollCompleted(res))
        {
            AiChatEntry bot_msg;
            bot_msg.role = "assistant";
            bot_msg.latency_ms = res.elapsed_ms;
            bot_msg.asset_path = res.saved_path;
            bot_msg.badge = res.model_used;
            if (res.ok)
            {
                bot_msg.text = res.summary + "\nAsset: " + ResourceIO::pathFilename(res.saved_path);
                ai_chat_history_.push_back(std::move(bot_msg));
                ai_scroll_to_bottom_ = true;
                if (engine.hasAssets()) engine.assets().scan();
                loadGeneratedSceneAsset(res.saved_path, &res.scene_json);
            }
            else
            {
                bot_msg.text = "Error: " + res.error;
                ai_chat_history_.push_back(std::move(bot_msg));
                ai_scroll_to_bottom_ = true;
                ai_status_ = bot_msg.text;
            }
        }

        if (scene_ == SceneKind::AiSceneStudio)
        {
            ECS::World &world = engine.world();
            ECS::Entity ring = world.findEntity("EnergyHalo");
            if (!world.isAlive(ring)) ring = world.findEntity("EnergyRing");
            if (world.isAlive(ring))
            {
                if (auto *tc = world.getComponent<ECS::TransformComponent>(ring))
                {
                    tc->rotation = Math::Quat::fromEuler(Math::Vec3(0.32f, time_ * 0.75f, 0.20f));
                    tc->local_dirty = true;
                }
            }
        }
    }

    void DemoApp::drawAiStudioPanel()
    {
        ImGuiIO &io = ImGui::GetIO();
        ImGui::SetNextWindowPos(ImVec2(10.0f, 32.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(435.0f, std::max(420.0f, io.DisplaySize.y - 44.0f)), ImGuiCond_FirstUseEver);

        if (!ImGui::Begin("AI Native Scene Studio", &show_ai_studio_))
        {
            ImGui::End();
            return;
        }

        if (!ai_initialized_config_)
        {
            ai_initialized_config_ = true;
            ai_generator_.client().autoDiscover();
            const AI::LlmConfig &cfg = ai_generator_.client().config();
            std::snprintf(ai_base_url_buf_, sizeof(ai_base_url_buf_), "%s", cfg.base_url.c_str());
            std::snprintf(ai_model_buf_, sizeof(ai_model_buf_), "%s", cfg.model.c_str());
            ai_use_external_3d_ = AI::External3DProvider::isConfigured();
        }

        const bool has_llm_key = ai_generator_.client().hasCredentials();
        const bool has_ext3d = AI::External3DProvider::isConfigured();

        // ---- Header Badge Bar ----
        ImGui::BeginGroup();
        if (has_llm_key)
            ImGui::TextColored(ImVec4(0.35f, 0.95f, 0.58f, 1.0f), "[LLM Auth Ready]");
        else
            ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.30f, 1.0f), "[No API Key - Local Fallback]");
        ImGui::SameLine();
        if (has_ext3d)
            ImGui::TextColored(ImVec4(0.28f, 0.92f, 1.0f, 1.0f), "[External 3D Ready]");
        else
            ImGui::TextColored(ImVec4(1.0f, 0.68f, 0.30f, 1.0f), "[3D Provider: Unconfigured]");
        ImGui::TextDisabled("Model: %s | Entities: %zu | Quota: %s",
                            ai_model_buf_,
                            engine.world().entityCount(),
                            ai_ext3d_quota_ >= 0 ? std::to_string(ai_ext3d_quota_).c_str() : "click Check");
        ImGui::SameLine();
        if (ImGui::SmallButton("Check Quota"))
        {
            AI::External3DProvider ext;
            std::string qerr;
            if (ext.getQuota(ai_ext3d_quota_, &qerr))
                ai_ext3d_status_ = "3D Provider Quota: " + std::to_string(ai_ext3d_quota_) + " credits";
            else
                ai_ext3d_status_ = "3D Provider Quota check failed: " + qerr;
            ai_status_ = ai_ext3d_status_;
        }
        ImGui::EndGroup();

        if (ImGui::CollapsingHeader("LLM Endpoint & Settings"))
        {
            const char *modes[] = {
                "Auto (Remote LLM -> Local Fallback)",
                "Remote LLM Strict (Remote Only)",
                "Local Semantic Synthesizer (Instant Offline)"
            };
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::Combo("##ai_mode", &ai_mode_index_, modes, 3);

            ImGui::InputText("Gateway URL", ai_base_url_buf_, sizeof(ai_base_url_buf_));
            ImGui::SetNextItemWidth(220.0f);
            ImGui::InputText("Model ID", ai_model_buf_, sizeof(ai_model_buf_));
            ImGui::SameLine();
            if (ImGui::Button("Probe /v1/models"))
            {
                AI::LlmConfig probe_cfg = ai_generator_.client().config();
                if (ai_base_url_buf_[0] != '\0') probe_cfg.base_url = ai_base_url_buf_;
                probe_cfg.timeout_seconds = 10;
                AI::LlmClient probe_client(probe_cfg);
                std::string best_model, perr;
                if (probe_client.listModels(ai_discovered_models_, &best_model, &perr))
                {
                    if (!best_model.empty())
                        std::snprintf(ai_model_buf_, sizeof(ai_model_buf_), "%s", best_model.c_str());
                    ai_status_ = "Discovered " + std::to_string(ai_discovered_models_.size()) +
                                 " models; selected '" + ai_model_buf_ + "'";
                }
                else
                {
                    ai_status_ = "Model probe note: " + perr;
                }
            }
            if (!ai_discovered_models_.empty())
            {
                if (ImGui::BeginCombo("Discovered Models", ai_model_buf_))
                {
                    for (const auto &m : ai_discovered_models_)
                    {
                        const bool sel = (m == ai_model_buf_);
                        if (ImGui::Selectable(m.c_str(), sel))
                            std::snprintf(ai_model_buf_, sizeof(ai_model_buf_), "%s", m.c_str());
                    }
                    ImGui::EndCombo();
                }
            }
        }

        ImGui::Separator();

        // ---- Quick Creative Prompt Chips ----
        ImGui::TextColored(ImVec4(0.58f, 0.82f, 1.0f, 1.0f), "Quick Scene Prompts:");
        for (int i = 0; i < (int)(sizeof(kAiPromptPresets) / sizeof(kAiPromptPresets[0])); ++i)
        {
            if (i % 3 != 0) ImGui::SameLine();
            ImGui::PushID(i);
            if (ImGui::SmallButton(kAiPromptPresets[i].label) && !ai_generator_.isBusy())
            {
                std::snprintf(ai_prompt_buf_, sizeof(ai_prompt_buf_), "%s", kAiPromptPresets[i].prompt);
                submitAiScenePrompt(ai_prompt_buf_, false);
            }
            ImGui::PopID();
        }

        ImGui::Spacing();

        // ---- Scrollable Chat Conversation Window ----
        const float footer_reserve = ai_show_json_preview_ ? 340.0f : 205.0f;
        const float chat_h = std::max(130.0f, ImGui::GetContentRegionAvail().y - footer_reserve);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.07f, 0.08f, 0.11f, 0.92f));
        if (ImGui::BeginChild("##ai_chat_scroll", ImVec2(0.0f, chat_h), true))
        {
            for (size_t i = 0; i < ai_chat_history_.size(); ++i)
            {
                const AiChatEntry &msg = ai_chat_history_[i];
                ImGui::PushID((int)i);
                const bool is_user = (msg.role == "user");
                if (is_user)
                {
                    ImGui::TextColored(ImVec4(0.45f, 0.78f, 1.0f, 1.0f), "You:");
                }
                else
                {
                    ImGui::TextColored(ImVec4(0.38f, 0.95f, 0.68f, 1.0f), "Genesis AI [%s]",
                                       msg.badge.empty() ? "Assistant" : msg.badge.c_str());
                    if (msg.latency_ms > 0.0)
                    {
                        ImGui::SameLine();
                        ImGui::TextDisabled("(%.0f ms)", msg.latency_ms);
                    }
                }
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextUnformatted(msg.text.c_str());
                ImGui::PopTextWrapPos();

                if (!msg.asset_path.empty() && ResourceIO::fileExists(msg.asset_path))
                {
                    if (ImGui::SmallButton("Load & Render Asset"))
                        loadGeneratedSceneAsset(msg.asset_path);
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", ResourceIO::pathFilename(msg.asset_path).c_str());
                }
                ImGui::Separator();
                ImGui::PopID();
            }

            if (ai_generator_.isBusy())
            {
                const char spinner[] = "|/-\\";
                const char c = spinner[(int)(ImGui::GetTime() * 8.0) & 3];
                const std::string pmsg = ai_generator_.progressMessage();
                ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.35f, 1.0f),
                                   "[%c] %s",
                                   c,
                                   pmsg.empty() ? "Requesting remote LLM & authoring .scene.json asset..." : pmsg.c_str());
            }
            if (ai_scroll_to_bottom_)
            {
                ImGui::SetScrollHereY(1.0f);
                ai_scroll_to_bottom_ = false;
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();

        // ---- Chat Input & Generate Controls ----
        ImGui::TextColored(ImVec4(0.58f, 0.82f, 1.0f, 1.0f), "Describe Scene (Chinese / English):");
        ImGui::InputTextMultiline("##ai_prompt_input", ai_prompt_buf_, sizeof(ai_prompt_buf_),
                                  ImVec2(-1.0f, 58.0f));

        ImGui::Checkbox("Refine Current Scene", &ai_refine_current_);
        ImGui::SameLine();
        ImGui::Checkbox("External 3D Hero", &ai_use_external_3d_);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(72.0f);
        ImGui::InputInt("MaxCr", &ai_ext3d_max_credits_, 0, 0);
        if (ai_ext3d_max_credits_ < 10) ai_ext3d_max_credits_ = 10;
        const bool busy = ai_generator_.isBusy();
        if (busy) ImGui::BeginDisabled();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.56f, 0.34f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.22f, 0.68f, 0.42f, 1.0f));
        if (ImGui::Button("Generate Asset & Render", ImVec2(-1.0f, 30.0f)))
        {
            if (scene_ != SceneKind::AiSceneStudio) scene_ = SceneKind::AiSceneStudio;
            submitAiScenePrompt(ai_prompt_buf_, false);
        }
        ImGui::PopStyleColor(2);
        if (busy) ImGui::EndDisabled();

        // ---- Asset Browser & Live Export ----
        if (!ai_saved_scenes_.empty())
        {
            std::string cur_label = ai_active_scene_path_.empty()
                                        ? "(select generated .scene.json)"
                                        : ResourceIO::pathFilename(ai_active_scene_path_);
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 165.0f);
            if (ImGui::BeginCombo("##saved_ai_scenes", cur_label.c_str()))
            {
                for (const auto &sp : ai_saved_scenes_)
                {
                    const bool sel = (sp == ai_active_scene_path_);
                    if (ImGui::Selectable(ResourceIO::pathFilename(sp).c_str(), sel))
                        loadGeneratedSceneAsset(sp);
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
        }
        if (ImGui::Button("Save World"))
        {
            std::string err;
            const std::string out_path = ai_export_path_[0] != '\0'
                                             ? std::string(ai_export_path_)
                                             : asset("scenes/ai_generated/studio_export.scene.json");
            if (Scene::saveToFile(engine, out_path, options.asset_dir, "AI Studio Exported Scene", &err))
            {
                ai_active_scene_path_ = out_path;
                ai_active_scene_json_ = readTextHelper(out_path);
                refreshAiSavedScenes();
                if (engine.hasAssets()) engine.assets().scan();
                ai_status_ = "Saved current world -> " + ResourceIO::pathFilename(out_path);
            }
            else ai_status_ = "Save failed: " + err;
        }
        ImGui::SameLine();
        ImGui::Checkbox("JSON", &ai_show_json_preview_);

        if (!ai_status_.empty())
            ImGui::TextColored(ImVec4(0.75f, 0.86f, 0.98f, 1.0f), "%s", ai_status_.c_str());

        if (ai_show_json_preview_ && !ai_active_scene_json_.empty())
        {
            ImGui::InputTextMultiline("##ai_json_view",
                                      const_cast<char *>(ai_active_scene_json_.c_str()),
                                      ai_active_scene_json_.size() + 1,
                                      ImVec2(-1.0f, 125.0f),
                                      ImGuiInputTextFlags_ReadOnly);
        }

        ImGui::End();
    }

    //======================================================================
    // 2. Visual Drag-and-Drop Pipeline Graph Studio
    //======================================================================

    void DemoApp::applyGraphPreset(int preset_index)
    {
        graph_preset_index_ = std::clamp(preset_index, 0, 3);
        Render::PipelinePreset preset = Render::PipelinePreset::SplitNeonVsPbr;
        switch (graph_preset_index_)
        {
        case 0: preset = Render::PipelinePreset::CinematicPbr; break;
        case 1: preset = Render::PipelinePreset::SplitNeonVsPbr; break;
        case 2: preset = Render::PipelinePreset::DreamySoftGlow; break;
        case 3: preset = Render::PipelinePreset::RetroCyberCrt; break;
        }
        Render::PipelineGraph &pg = engine.render().pipelineGraph();
        pg.loadPreset(preset);
        graph_selected_node_ = pg.nodes().empty() ? 0 : pg.nodes().front().id;
        graph_editor_status_ = std::string("Loaded preset: ") + pg.name();
    }

    void DemoApp::buildGraphStudioScene()
    {
        Render::RenderSystem &rs = engine.render();
        Render::RenderSettings &s = rs.settings();
        s.use_pipeline_graph = true;
        s.framegraph = true;
        s.shadows_enabled = true;
        s.shadow_map_size = 1024;
        s.show_skybox = true;
        s.sky_mode = Render::SkyMode::Procedural;
        s.sky_tint = Math::Color(0.14f, 0.24f, 0.48f, 1.0f);
        s.ground_tint = Math::Color(0.04f, 0.05f, 0.08f, 1.0f);
        s.ambient_color = Math::Color(0.08f, 0.10f, 0.15f, 1.0f);
        s.ambient_intensity = 0.85f;
        s.use_ibl = true;
        s.env_intensity = 0.85f;
        s.exposure = 1.18f;
        s.tonemap_mode = Render::TonemapMode::Aces;

        ECS::World &world = engine.world();

        // Camera positioned so upper viewport frames the rich 3D stage clearly above the Graph Editor dock.
        camera_ = world.createEntity("MainCamera");
        {
            ECS::TransformComponent tc;
            tc.position = Math::Vec3(0.0f, 2.55f, 7.6f);
            tc.rotation = Math::Quat::lookRotation(Math::Vec3(0.0f, 0.45f, 0.0f) - tc.position, Math::Vec3(0, 1, 0));
            world.addComponent<ECS::TransformComponent>(camera_, tc);

            ECS::CameraComponent cam;
            cam.fov_degrees = 48.0f;
            cam.near_plane = 0.08f;
            cam.far_plane = 220.0f;
            world.addComponent<ECS::CameraComponent>(camera_, cam);

            ECS::CameraControllerComponent ctrl;
            ctrl.orbit_target = Math::Vec3(0.0f, 0.45f, 0.0f);
            ctrl.orbit_distance = 7.9f;
            ctrl.orbit_pitch_degrees = 15.0f;
            ctrl.orbit_yaw_degrees = 0.0f;
            world.addComponent<ECS::CameraControllerComponent>(camera_, ctrl);
        }

        // Directional Sun + Warm / Cyan accent point lights
        sun_ = world.createEntity("Sun");
        {
            ECS::TransformComponent tc;
            sun_elevation_ = 44.0f;
            sun_azimuth_ = 32.0f;
            const float el = Math::toRadians(sun_elevation_), az = Math::toRadians(sun_azimuth_);
            Math::Vec3 dir(std::cos(el) * std::sin(az), -std::sin(el), std::cos(el) * std::cos(az));
            tc.rotation = Math::Quat::lookRotation(dir, Math::Vec3(0, 1, 0));
            world.addComponent<ECS::TransformComponent>(sun_, tc);

            ECS::LightComponent lc;
            lc.type = ECS::LightType::Directional;
            lc.color = Math::Color(1.0f, 0.95f, 0.86f, 1.0f);
            lc.intensity = 3.8f;
            world.addComponent<ECS::LightComponent>(sun_, lc);
        }
        warm_ = world.createEntity("WarmAccent");
        {
            ECS::TransformComponent tc;
            tc.position = Math::Vec3(-3.2f, 2.2f, 2.2f);
            world.addComponent<ECS::TransformComponent>(warm_, tc);
            ECS::LightComponent lc;
            lc.type = ECS::LightType::Point;
            lc.color = Math::Color(1.0f, 0.45f, 0.18f, 1.0f);
            lc.intensity = 18.0f;
            lc.range = 14.0f;
            world.addComponent<ECS::LightComponent>(warm_, lc);
        }
        cool_ = world.createEntity("CyanAccent");
        {
            ECS::TransformComponent tc;
            tc.position = Math::Vec3(3.2f, 2.2f, 2.2f);
            world.addComponent<ECS::TransformComponent>(cool_, tc);
            ECS::LightComponent lc;
            lc.type = ECS::LightType::Point;
            lc.color = Math::Color(0.18f, 0.85f, 1.0f, 1.0f);
            lc.intensity = 18.0f;
            lc.range = 14.0f;
            world.addComponent<ECS::LightComponent>(cool_, lc);
        }

        // Studio Reflective Floor
        Render::RenderScene &rscene = rs.scene();
        auto floor_mat = rscene.createMaterial("GraphStudioFloor");
        floor_mat->base_color = Math::Color(0.11f, 0.12f, 0.16f, 1.0f);
        floor_mat->metallic = 0.65f;
        floor_mat->roughness = 0.24f;
        std::string checker = asset("textures/checker_albedo.png");
        if (ResourceIO::fileExists(checker))
        {
            floor_mat->setTexture(Render::TextureSlot::BaseColor, checker);
            floor_mat->uv_scale = Math::Vec2(8.0f, 8.0f);
        }
        spawnMesh("StudioFloor", Reflect::createMeshAsset("plane", 22.0f, 1), floor_mat, Math::Vec3(0.0f, 0.0f, 0.0f));

        // Centerpiece Pedestal + Hero Hypercar
        auto pedestal_mat = rscene.createMaterial("PedestalDarkChrome");
        pedestal_mat->base_color = Math::Color(0.18f, 0.20f, 0.26f, 1.0f);
        pedestal_mat->metallic = 0.9f;
        pedestal_mat->roughness = 0.18f;
        {
            ECS::Entity ped = spawnMesh("CenterPedestal", Reflect::createMeshAsset("box", 1.0f, 1),
                                        pedestal_mat, Math::Vec3(0.0f, 0.09f, 0.0f));
            if (auto *tc = world.getComponent<ECS::TransformComponent>(ped))
                tc->setScale(Math::Vec3(3.4f, 0.18f, 2.2f));
        }

        const std::string hero_glb = asset("models/bugadi.glb");
        if (ResourceIO::fileExists(hero_glb))
        {
            std::shared_ptr<ModelData> mdata = ResourceIO::loadModel(hero_glb);
            if (mdata && !mdata->meshes.empty())
            {
                const Math::Vec3 ext = mdata->bounds.maxPoint - mdata->bounds.minPoint;
                const float max_dim = std::max({ext.x, ext.y, ext.z, 0.001f});
                const float norm_s = 3.0f / max_dim;
                const Math::Vec3 center = (mdata->bounds.minPoint + mdata->bounds.maxPoint) * 0.5f;
                const float y_pos = 0.18f - mdata->bounds.minPoint.y * norm_s;
                graph_hero_ = engine.spawnModel(hero_glb,
                                                Math::Vec3(-center.x * norm_s, y_pos, -center.z * norm_s),
                                                norm_s, "HeroHypercar");
            }
        }
        if (!world.isAlive(graph_hero_))
        {
            auto hero_mat = rscene.createMaterial("HeroSculptureGold");
            hero_mat->base_color = Math::Color(1.0f, 0.78f, 0.32f, 1.0f);
            hero_mat->metallic = 1.0f;
            hero_mat->roughness = 0.15f;
            graph_hero_ = spawnMesh("HeroSculpture", Reflect::createMeshAsset("sphere", 1.25f, 48),
                                    hero_mat, Math::Vec3(0.0f, 1.15f, 0.0f));
        }

        // Emissive Neon Halo Ring
        auto halo_mat = rscene.createMaterial("NeonEnergyRing");
        halo_mat->base_color = Math::Color(0.20f, 0.95f, 1.0f, 1.0f);
        halo_mat->emissive = Math::Color(0.18f, 0.90f, 1.0f, 1.0f);
        halo_mat->emissive_strength = 4.8f;
        halo_mat->roughness = 0.12f;
        graph_ring_ = spawnMesh("NeonEnergyHalo", Reflect::createMeshAsset("torus", 1.75f, 48),
                                halo_mat, Math::Vec3(0.0f, 1.65f, -0.6f));

        // 4 Reference Material Spheres (Gold, Subsurface Jade, Velvet Cloth, Emissive Ruby)
        {
            auto gold = rscene.createMaterial("RefGold");
            gold->base_color = Math::Color(1.0f, 0.78f, 0.30f, 1.0f);
            gold->metallic = 1.0f;
            gold->roughness = 0.14f;
            spawnMesh("SphereGold", Reflect::createMeshAsset("sphere", 0.52f, 40), gold, Math::Vec3(-2.7f, 0.52f, 0.7f));

            auto jade = rscene.createMaterial("RefSubsurfaceJade");
            jade->shading = Render::MaterialShading::Subsurface;
            jade->base_color = Math::Color(0.16f, 0.82f, 0.52f, 1.0f);
            jade->subsurface = 0.85f;
            jade->subsurface_color = Math::Color(0.25f, 1.0f, 0.65f, 1.0f);
            jade->roughness = 0.25f;
            spawnMesh("SphereJade", Reflect::createMeshAsset("sphere", 0.52f, 40), jade, Math::Vec3(-1.85f, 0.52f, 1.65f));

            auto velvet = rscene.createMaterial("RefVelvetCloth");
            velvet->shading = Render::MaterialShading::Cloth;
            velvet->base_color = Math::Color(0.62f, 0.16f, 0.78f, 1.0f);
            velvet->sheen = 0.92f;
            velvet->sheen_color = Math::Color(0.95f, 0.68f, 1.0f, 1.0f);
            velvet->roughness = 0.65f;
            spawnMesh("SphereVelvet", Reflect::createMeshAsset("sphere", 0.52f, 40), velvet, Math::Vec3(1.85f, 0.52f, 1.65f));

            auto ruby_emissive = rscene.createMaterial("RefCrimsonCore");
            ruby_emissive->base_color = Math::Color(1.0f, 0.24f, 0.38f, 1.0f);
            ruby_emissive->emissive = Math::Color(1.0f, 0.20f, 0.35f, 1.0f);
            ruby_emissive->emissive_strength = 3.5f;
            ruby_emissive->metallic = 0.3f;
            ruby_emissive->roughness = 0.2f;
            spawnMesh("SphereRuby", Reflect::createMeshAsset("sphere", 0.52f, 40), ruby_emissive, Math::Vec3(2.7f, 0.52f, 0.7f));
        }

        // Background Architectural Pillars
        auto pillar_mat = rscene.createMaterial("StudioPillar");
        pillar_mat->base_color = Math::Color(0.72f, 0.75f, 0.82f, 1.0f);
        pillar_mat->metallic = 0.25f;
        pillar_mat->roughness = 0.38f;
        for (int i = -2; i <= 2; ++i)
        {
            if (i == 0) continue;
            ECS::Entity col = spawnMesh("ArchPillar_" + std::to_string(i + 2),
                                        Reflect::createMeshAsset("box", 1.0f, 1),
                                        pillar_mat, Math::Vec3(i * 1.65f, 1.5f, -2.8f));
            if (auto *tc = world.getComponent<ECS::TransformComponent>(col))
                tc->setScale(Math::Vec3(0.42f, 3.0f, 0.42f));
        }

        // Deterministic 3D Magic Emitter
        {
            ECS::Entity pe_ent = world.createEntity("StudioSparks");
            ECS::TransformComponent tc;
            tc.position = Math::Vec3(0.0f, 0.35f, -0.6f);
            world.addComponent<ECS::TransformComponent>(pe_ent, tc);
            ECS::ParticleEmitterComponent pe;
            pe.capacity = 260;
            pe.emission_rate = 42.0f;
            pe.lifetime_min = 1.4f;
            pe.lifetime_max = 2.6f;
            pe.speed_min = 0.8f;
            pe.speed_max = 2.0f;
            pe.direction = Math::Vec3(0.0f, 1.0f, 0.0f);
            pe.spread = 38.0f;
            pe.gravity = Math::Vec3(0.0f, 0.35f, 0.0f);
            pe.turbulence = 1.2f;
            pe.shape = ECS::EmissionShape::Ring;
            pe.shape_radius = 1.65f;
            pe.base_size = 0.09f;
            pe.blend_mode = ECS::BlendMode::Additive;
            pe.additive = true;
            pe.prewarm = 1.2f;
            pe.seed = 20261130u;
            pe.color_gradient = {
                {0.0f, Math::Color(0.25f, 0.95f, 1.0f, 0.95f)},
                {0.5f, Math::Color(1.0f, 0.65f, 0.25f, 0.85f)},
                {1.0f, Math::Color(0.95f, 0.20f, 0.85f, 0.0f)},
            };
            world.addComponent<ECS::ParticleEmitterComponent>(pe_ent, pe);
        }

        // Bake IBL
        {
            Render::RenderSystem::IblBakeSettings ibl;
            ibl.cubemap_size = 128;
            ibl.irradiance_size = 32;
            ibl.prefiltered_size = 128;
            ibl.brdf_lut_size = 128;
            ibl.prefilter_samples = 64;
            std::string hdr = asset("textures/sky_equirect.hdr");
            if (ResourceIO::fileExists(hdr)) rs.bakeIBL(hdr, ibl);
            else rs.bakeProceduralIBL(ibl);
        }

        // Initialize or load requested Pipeline Graph
        if (!options.graph_preset.empty())
        {
            const std::string gp = options.graph_preset;
            if (gp == "pbr" || gp == "cinematic") applyGraphPreset(0);
            else if (gp == "split" || gp == "neon") applyGraphPreset(1);
            else if (gp == "dreamy" || gp == "glow") applyGraphPreset(2);
            else if (gp == "cyber" || gp == "crt") applyGraphPreset(3);
            else if (ResourceIO::fileExists(gp))
            {
                std::string gerr;
                if (rs.pipelineGraph().loadFromFile(gp, &gerr))
                    graph_editor_status_ = "Loaded graph: " + ResourceIO::pathFilename(gp);
                else
                    applyGraphPreset(1);
            }
            else applyGraphPreset(1);
        }
        else if (rs.pipelineGraph().nodes().empty())
        {
            applyGraphPreset(graph_preset_index_);
        }
        else
        {
            rs.pipelineGraph().compile();
        }
    }

    void DemoApp::updateGraphStudio(float dt)
    {
        (void)dt;
        engine.render().settings().pipeline_graph_keep_node_textures =
            (show_graph_studio_ && graph_show_thumbnails_);
        if (scene_ != SceneKind::GraphStudio || !graph_animate_scene_) return;
        ECS::World &world = engine.world();
        if (world.isAlive(graph_ring_))
        {
            if (auto *tc = world.getComponent<ECS::TransformComponent>(graph_ring_))
            {
                tc->rotation = Math::Quat::fromEuler(Math::Vec3(0.38f, time_ * 0.85f, 0.26f));
                tc->local_dirty = true;
            }
        }
        if (world.isAlive(graph_hero_))
        {
            if (auto *tc = world.getComponent<ECS::TransformComponent>(graph_hero_))
            {
                tc->rotation = Math::Quat::fromAxisAngle(Math::Vec3(0.0f, 1.0f, 0.0f), std::sin(time_ * 0.45f) * 0.42f);
                tc->local_dirty = true;
            }
        }
    }

    void DemoApp::drawGraphStudioPanel()
    {
        ImGuiIO &io = ImGui::GetIO();
        const float win_w = std::max(760.0f, io.DisplaySize.x - 20.0f);
        const float win_h = Math::clampf(io.DisplaySize.y * 0.48f, 320.0f, 410.0f);
        ImGui::SetNextWindowPos(ImVec2(10.0f, io.DisplaySize.y - win_h - 8.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(win_w, win_h), ImGuiCond_FirstUseEver);

        if (!ImGui::Begin("Visual Pipeline Graph Editor (Drag Components & Wire Nodes)", &show_graph_studio_))
        {
            ImGui::End();
            return;
        }

        Render::RenderSystem &rs = engine.render();
        Render::RenderSettings &settings = rs.settings();
        Render::PipelineGraph &pg = rs.pipelineGraph();
        if (pg.isDirty()) pg.compile();

        // ---- Top Toolbar ----
        ImGui::Checkbox("Drive GPU Pipeline", &settings.use_pipeline_graph);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(195.0f);
        const char *preset_names[] = {
            "Preset: Cinematic PBR",
            "Preset: Split Neon vs PBR",
            "Preset: Dreamy Soft Glow",
            "Preset: Retro Cyber CRT"
        };
        if (ImGui::Combo("##graph_preset_combo", &graph_preset_index_, preset_names, 4))
        {
            settings.use_pipeline_graph = true;
            applyGraphPreset(graph_preset_index_);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Reset Pan")) { graph_pan_x_ = 26.0f; graph_pan_y_ = 34.0f; }
        ImGui::SameLine();
        ImGui::Checkbox("GPU Thumbnails", &graph_show_thumbnails_);
        ImGui::SameLine();
        ImGui::Checkbox("Animate Stage", &graph_animate_scene_);

        if (pg.soloNode() != 0)
        {
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.52f, 0.12f, 1.0f));
            if (ImGui::SmallButton("Clear SOLO Preview"))
                pg.setSoloNode(0);
            ImGui::PopStyleColor();
        }

        ImGui::SameLine();
        if (ImGui::SmallButton("Save .graph.json"))
        {
            std::string gerr;
            const std::string out = graph_io_path_[0] != '\0'
                                        ? std::string(graph_io_path_)
                                        : asset("pipelines/custom_pipeline.graph.json");
            std::error_code ec;
            std::filesystem::create_directories(ResourceIO::pathDirectory(out), ec);
            if (pg.saveToFile(out, &gerr))
                graph_editor_status_ = "Saved -> " + ResourceIO::pathFilename(out);
            else
                graph_editor_status_ = "Save error: " + gerr;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Load .graph.json"))
        {
            std::string gerr;
            const std::string in = graph_io_path_[0] != '\0'
                                       ? std::string(graph_io_path_)
                                       : asset("pipelines/custom_pipeline.graph.json");
            if (pg.loadFromFile(in, &gerr))
                graph_editor_status_ = "Loaded <- " + ResourceIO::pathFilename(in);
            else
                graph_editor_status_ = "Load error: " + gerr;
        }

        const uint32_t live_cnt = pg.liveNodeCount();
        const uint32_t total_cnt = (uint32_t)pg.nodes().size();
        const uint32_t culled_cnt = pg.culledNodeCount();
        const uint32_t pool_rts = pg.lastPeakTransientTargets();
        ImGui::SameLine();
        ImGui::TextColored(live_cnt > 0 ? ImVec4(0.42f, 0.95f, 0.62f, 1.0f) : ImVec4(1.0f, 0.45f, 0.45f, 1.0f),
                           "| Live: %u/%u (Culled: %u, Pool RTs: %u)", live_cnt, total_cnt, culled_cnt, pool_rts);

        ImGui::Separator();

        const float avail_h = std::max(160.0f, ImGui::GetContentRegionAvail().y - 2.0f);
        const float palette_w = 182.0f;
        const float inspector_w = 235.0f;
        const float canvas_w = std::max(260.0f, ImGui::GetContentRegionAvail().x - palette_w - inspector_w - 16.0f);

        // =====================================================================
        // Left Column: Draggable Node Component Palette
        // =====================================================================
        ImGui::BeginChild("##graph_palette", ImVec2(palette_w, avail_h), true);
        ImGui::TextColored(ImVec4(0.58f, 0.84f, 1.0f, 1.0f), "Drag Component to Canvas:");
        ImGui::Separator();

        for (uint32_t k = 0; k < (uint32_t)Render::GraphNodeKind::Count; ++k)
        {
            const auto kind = (Render::GraphNodeKind)k;
            if (kind == Render::GraphNodeKind::ViewportOutput) continue;
            const Render::GraphNodeSpec &spec = Render::PipelineGraph::nodeSpec(kind);

            ImGui::PushID((int)k);
            const ImU32 badge_col = specHeaderColor(spec, true, false);
            ImGui::ColorButton("##cat_col", ImGui::ColorConvertU32ToFloat4(badge_col),
                               ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop, ImVec2(10.0f, 18.0f));
            ImGui::SameLine();
            if (ImGui::Button(spec.display_name, ImVec2(palette_w - 34.0f, 20.0f)))
            {
                const float spawn_x = -graph_pan_x_ + canvas_w * 0.42f;
                const float spawn_y = -graph_pan_y_ + avail_h * 0.35f;
                graph_selected_node_ = pg.addNode(kind, Math::Vec2(spawn_x, spawn_y));
                pg.compile();
                graph_editor_status_ = std::string("Added ") + spec.display_name;
            }
            if (ImGui::IsItemHovered() && spec.tooltip && spec.tooltip[0])
                ImGui::SetTooltip("%s", spec.tooltip);

            if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID))
            {
                const int payload_kind = (int)kind;
                ImGui::SetDragDropPayload("GENESIS_GRAPH_NODE_KIND", &payload_kind, sizeof(int));
                ImGui::Text("+ Drop '%s' onto Canvas", spec.display_name);
                ImGui::EndDragDropSource();
            }
            ImGui::PopID();
        }

        if (!graph_editor_status_.empty())
        {
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(ImVec4(0.75f, 0.88f, 1.0f, 1.0f), "%s", graph_editor_status_.c_str());
            ImGui::PopTextWrapPos();
        }
        ImGui::EndChild();

        ImGui::SameLine();

        // =====================================================================
        // Center Column: Interactive 2D Bezier Node Graph Canvas
        // =====================================================================
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.065f, 0.072f, 0.092f, 0.97f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::BeginChild("##graph_canvas", ImVec2(canvas_w, avail_h), true,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoMove);

        const ImVec2 canvas_p0 = ImGui::GetCursorScreenPos();
        const ImVec2 canvas_sz = ImGui::GetContentRegionAvail();
        const ImVec2 canvas_p1(canvas_p0.x + canvas_sz.x, canvas_p0.y + canvas_sz.y);
        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->PushClipRect(canvas_p0, canvas_p1, true);

        // Dual-density engineering grid
        const float grid_step = 24.0f;
        for (float x = std::fmod(graph_pan_x_, grid_step); x < canvas_sz.x; x += grid_step)
        {
            const bool major = std::fabs(std::fmod(x - graph_pan_x_, grid_step * 5.0f)) < 1.0f;
            dl->AddLine(ImVec2(canvas_p0.x + x, canvas_p0.y), ImVec2(canvas_p0.x + x, canvas_p1.y),
                        major ? IM_COL32(55, 62, 78, 120) : IM_COL32(36, 40, 52, 85));
        }
        for (float y = std::fmod(graph_pan_y_, grid_step); y < canvas_sz.y; y += grid_step)
        {
            const bool major = std::fabs(std::fmod(y - graph_pan_y_, grid_step * 5.0f)) < 1.0f;
            dl->AddLine(ImVec2(canvas_p0.x, canvas_p0.y + y), ImVec2(canvas_p1.x, canvas_p0.y + y),
                        major ? IM_COL32(55, 62, 78, 120) : IM_COL32(36, 40, 52, 85));
        }

        const ImVec2 origin(canvas_p0.x + graph_pan_x_, canvas_p0.y + graph_pan_y_);

        // Pan canvas with Right Mouse or Middle Mouse drag
        if (ImGui::IsWindowHovered() && !ImGui::IsAnyItemActive() &&
            (ImGui::IsMouseDragging(ImGuiMouseButton_Right, 0.0f) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f)))
        {
            graph_pan_x_ += io.MouseDelta.x;
            graph_pan_y_ += io.MouseDelta.y;
        }

        struct PinAnchor
        {
            uint32_t node_id = 0;
            uint32_t slot_index = 0;
            bool is_output = false;
            Render::GraphPinType type = Render::GraphPinType::ColorImage;
            ImVec2 pos;
        };
        std::vector<PinAnchor> pin_anchors;
        pin_anchors.reserve(pg.nodes().size() * 4);

        const float node_w = 166.0f;
        const float header_h = 22.0f;
        const float pin_row_h = 18.0f;

        auto findAnchor = [&](uint32_t nid, uint32_t slot, bool is_out) -> const PinAnchor *
        {
            for (const auto &a : pin_anchors)
                if (a.node_id == nid && a.slot_index == slot && a.is_output == is_out) return &a;
            return nullptr;
        };

        for (const auto &n : pg.nodes())
        {
            const Render::GraphNodeSpec &spec = Render::PipelineGraph::nodeSpec(n.kind);
            const ImVec2 np(origin.x + n.pos.x, origin.y + n.pos.y);
            for (uint32_t i = 0; i < (uint32_t)spec.inputs.size(); ++i)
            {
                PinAnchor a;
                a.node_id = n.id;
                a.slot_index = i;
                a.is_output = false;
                a.type = spec.inputs[i].type;
                a.pos = ImVec2(np.x, np.y + header_h + 10.0f + i * pin_row_h);
                pin_anchors.push_back(a);
            }
            for (uint32_t i = 0; i < (uint32_t)spec.outputs.size(); ++i)
            {
                PinAnchor a;
                a.node_id = n.id;
                a.slot_index = i;
                a.is_output = true;
                a.type = spec.outputs[i].type;
                a.pos = ImVec2(np.x + node_w, np.y + header_h + 10.0f + i * pin_row_h);
                pin_anchors.push_back(a);
            }
        }

        // Draw existing Bezier wires + animated data-flow pulse dots
        const float anim_phase = std::fmod((float)ImGui::GetTime() * 0.65f, 1.0f);
        for (const auto &lnk : pg.links())
        {
            const PinAnchor *src = findAnchor(lnk.from_node, lnk.from_slot, true);
            const PinAnchor *dst = findAnchor(lnk.to_node, lnk.to_slot, false);
            if (!src || !dst) continue;

            const auto *dst_node = pg.findNode(lnk.to_node);
            const bool live_wire = dst_node && dst_node->live && dst_node->enabled;
            const float dist = std::max(45.0f, std::fabs(dst->pos.x - src->pos.x) * 0.5f);
            const ImVec2 c1(src->pos.x + dist, src->pos.y);
            const ImVec2 c2(dst->pos.x - dist, dst->pos.y);

            const ImU32 col = pinTypeColor(src->type, live_wire ? 0.92f : 0.30f);
            dl->AddBezierCubic(src->pos, c1, c2, dst->pos, col, live_wire ? 2.8f : 1.6f);

            if (live_wire)
            {
                const ImVec2 pulse = cubicBezierPoint(src->pos, c1, c2, dst->pos, anim_phase);
                dl->AddCircleFilled(pulse, 4.0f, IM_COL32(255, 255, 255, 225));
            }
        }

        // Draw Node Cards
        uint32_t node_to_delete = 0;
        bool graph_dirty = false;

        for (size_t ni = 0; ni < pg.nodes().size(); ++ni)
        {
            Render::GraphNode &node = pg.nodes()[ni];
            const Render::GraphNodeSpec &spec = Render::PipelineGraph::nodeSpec(node.kind);
            ImGui::PushID((int)node.id);

            const size_t pin_rows = std::max(spec.inputs.size(), spec.outputs.size());
            const bool has_inline_slider = (node.kind != Render::GraphNodeKind::ViewportOutput &&
                                            node.kind != Render::GraphNodeKind::DirectionalShadow);
            RHI::RHITexture *thumb_tex = (graph_show_thumbnails_ && node.live &&
                                          node.kind != Render::GraphNodeKind::DirectionalShadow)
                                             ? rs.pipelineNodeTexture(node.id)
                                             : nullptr;
            const float inline_h = has_inline_slider ? 24.0f : 4.0f;
            const float thumb_h = thumb_tex ? 64.0f : 0.0f;
            const float node_h = header_h + 8.0f + (float)pin_rows * pin_row_h + inline_h + thumb_h + 6.0f;

            const ImVec2 nmin(origin.x + node.pos.x, origin.y + node.pos.y);
            const ImVec2 nmax(nmin.x + node_w, nmin.y + node_h);
            const bool is_sel = (graph_selected_node_ == node.id);
            const bool is_solo = (pg.soloNode() == node.id);

            dl->AddRectFilled(ImVec2(nmin.x + 3.0f, nmin.y + 4.0f), ImVec2(nmax.x + 3.0f, nmax.y + 4.0f),
                              IM_COL32(0, 0, 0, 110), 6.0f);
            dl->AddRectFilled(nmin, nmax,
                              node.live ? IM_COL32(28, 32, 42, 240) : IM_COL32(22, 24, 30, 165), 6.0f);
            dl->AddRectFilled(nmin, ImVec2(nmax.x, nmin.y + header_h),
                              specHeaderColor(spec, node.live, is_solo), 6.0f, ImDrawFlags_RoundCornersTop);
            dl->AddRect(nmin, nmax,
                        is_sel ? IM_COL32(110, 205, 255, 255) : IM_COL32(68, 76, 96, 185),
                        6.0f, 0, is_sel ? 2.2f : 1.0f);

            char title_buf[96];
            if (node.live && node.execution_order >= 0)
                std::snprintf(title_buf, sizeof(title_buf), "#%d %s", node.execution_order + 1, node.title.c_str());
            else
                std::snprintf(title_buf, sizeof(title_buf), "[CULLED] %s", node.title.c_str());
            dl->AddText(ImVec2(nmin.x + 6.0f, nmin.y + 4.0f),
                        node.live ? IM_COL32(248, 250, 255, 255) : IM_COL32(165, 170, 180, 190), title_buf);

            const float btn_zone_w = (node.kind == Render::GraphNodeKind::ViewportOutput) ? 24.0f : 44.0f;
            ImGui::SetCursorScreenPos(nmin);
            ImGui::InvisibleButton("##hdr_drag", ImVec2(node_w - btn_zone_w, header_h));
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
                graph_selected_node_ = node.id;
            if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f))
            {
                node.pos.x += io.MouseDelta.x;
                node.pos.y += io.MouseDelta.y;
            }

            if (node.kind != Render::GraphNodeKind::DirectionalShadow)
            {
                ImGui::SetCursorScreenPos(ImVec2(nmax.x - btn_zone_w + 2.0f, nmin.y + 2.0f));
                if (ImGui::SmallButton(is_solo ? "S*" : "S"))
                {
                    pg.setSoloNode(is_solo ? 0 : node.id);
                    graph_editor_status_ = is_solo ? "Cleared Solo preview" : ("Solo previewing: " + node.title);
                }
            }
            if (node.kind != Render::GraphNodeKind::ViewportOutput)
            {
                ImGui::SetCursorScreenPos(ImVec2(nmax.x - 19.0f, nmin.y + 2.0f));
                if (ImGui::SmallButton("X"))
                    node_to_delete = node.id;
            }

            // Input & Output Pin Labels
            for (uint32_t pi = 0; pi < (uint32_t)spec.inputs.size(); ++pi)
            {
                const float py = nmin.y + header_h + 10.0f + pi * pin_row_h;
                dl->AddText(ImVec2(nmin.x + 10.0f, py - 6.0f), IM_COL32(205, 214, 230, 230),
                            spec.inputs[pi].name);
            }
            for (uint32_t pi = 0; pi < (uint32_t)spec.outputs.size(); ++pi)
            {
                const float py = nmin.y + header_h + 10.0f + pi * pin_row_h;
                const ImVec2 tsz = ImGui::CalcTextSize(spec.outputs[pi].name);
                dl->AddText(ImVec2(nmax.x - 10.0f - tsz.x, py - 6.0f), IM_COL32(205, 214, 230, 230),
                            spec.outputs[pi].name);
            }

            // Inline Quick Parameter Widget inside the Node Card
            float content_y = nmin.y + header_h + 6.0f + (float)pin_rows * pin_row_h;
            if (has_inline_slider)
            {
                ImGui::SetCursorScreenPos(ImVec2(nmin.x + 8.0f, content_y));
                ImGui::PushItemWidth(node_w - 16.0f);
                if (node.kind == Render::GraphNodeKind::TwoWayBlend)
                {
                    ImGui::SliderFloat("##mix", &node.params.x, 0.0f, 1.0f,
                                       node.mode == 0 ? "Split %.2f" : "Mix %.2f");
                }
                else if (node.kind == Render::GraphNodeKind::Bloom)
                {
                    ImGui::SliderFloat("##bloom_i", &node.params.z, 0.0f, 1.5f, "Glow %.2f");
                }
                else if (node.kind == Render::GraphNodeKind::SSAO)
                {
                    ImGui::SliderFloat("##ssao_i", &node.params.y, 0.0f, 3.0f, "AO %.2f");
                }
                else if (node.kind == Render::GraphNodeKind::HdrComposite)
                {
                    ImGui::SliderFloat("##exp", &node.params.x, 0.2f, 3.0f, "Exp %.2f");
                }
                else if (node.kind == Render::GraphNodeKind::StylizedFX)
                {
                    const char *mnames[] = {"Pixel", "Poster", "Scan"};
                    ImGui::Combo("##styl_m", &node.mode, mnames, 3);
                }
                else if (node.kind == Render::GraphNodeKind::ScenePass)
                {
                    const char *snames[] = {"PBR Lit", "Phong", "Unlit"};
                    ImGui::Combo("##sc_m", &node.mode, snames, 3);
                }
                else
                {
                    ImGui::SliderFloat("##amt", &node.params.x, 0.0f, 1.0f, "Amt %.2f");
                }
                if (ImGui::IsItemActivated()) graph_selected_node_ = node.id;
                ImGui::PopItemWidth();
                content_y += inline_h;
            }

            // Live GPU Output Thumbnail
            if (thumb_tex)
            {
                const float tw = node_w - 16.0f;
                const float th = 58.0f;
                ImGui::SetCursorScreenPos(ImVec2(nmin.x + 8.0f, content_y + 2.0f));
                ImGui::Image((ImTextureID)thumb_tex, ImVec2(tw, th), ImVec2(0.0f, 1.0f), ImVec2(1.0f, 0.0f),
                             ImVec4(1, 1, 1, 1), ImVec4(0.35f, 0.42f, 0.55f, 0.8f));
                if (ImGui::IsItemClicked()) graph_selected_node_ = node.id;
            }

            ImGui::PopID();
        }

        // Draw Pin Circles & Handle Interactive Drag-to-Wire Connections
        const PinAnchor *hovered_pin = nullptr;
        for (size_t pi = 0; pi < pin_anchors.size(); ++pi)
        {
            const PinAnchor &pa = pin_anchors[pi];
            const float dx = io.MousePos.x - pa.pos.x;
            const float dy = io.MousePos.y - pa.pos.y;
            const bool hov = (dx * dx + dy * dy) <= (9.5f * 9.5f);
            if (hov) hovered_pin = &pa;

            bool compatible_highlight = false;
            if (graph_dragging_link_ && pa.is_output != graph_drag_is_output_ && pa.node_id != graph_drag_node_)
            {
                const PinAnchor *drag_src = findAnchor(graph_drag_node_, graph_drag_pin_, graph_drag_is_output_);
                if (drag_src)
                {
                    compatible_highlight = graph_drag_is_output_
                                               ? Render::PipelineGraph::pinsCompatible(drag_src->type, pa.type)
                                               : Render::PipelineGraph::pinsCompatible(pa.type, drag_src->type);
                }
            }

            const float radius = hov ? 6.8f : (compatible_highlight ? 6.2f : 5.0f);
            dl->AddCircleFilled(pa.pos, radius, pinTypeColor(pa.type, 1.0f));
            dl->AddCircle(pa.pos, radius + 1.0f,
                          compatible_highlight ? IM_COL32(255, 255, 255, 255) : IM_COL32(15, 18, 24, 230), 0, 1.5f);

            if (hov && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            {
                graph_dragging_link_ = true;
                graph_drag_node_ = pa.node_id;
                graph_drag_pin_ = pa.slot_index;
                graph_drag_is_output_ = pa.is_output;
            }
            if (hov && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
            {
                if (!pa.is_output)
                {
                    pg.disconnectInput(pa.node_id, pa.slot_index);
                    graph_dirty = true;
                    graph_editor_status_ = "Disconnected input pin";
                }
                else
                {
                    std::vector<uint32_t> rm;
                    for (const auto &l : pg.links())
                        if (l.from_node == pa.node_id && l.from_slot == pa.slot_index) rm.push_back(l.id);
                    for (uint32_t lid : rm) pg.removeLink(lid);
                    graph_dirty = true;
                    graph_editor_status_ = "Disconnected output pin";
                }
            }
        }

        // Active Wire Drag Preview & Drop-to-Connect
        if (graph_dragging_link_)
        {
            const PinAnchor *start = findAnchor(graph_drag_node_, graph_drag_pin_, graph_drag_is_output_);
            if (start)
            {
                const ImVec2 p0 = graph_drag_is_output_ ? start->pos : io.MousePos;
                const ImVec2 p3 = graph_drag_is_output_ ? io.MousePos : start->pos;
                const float d = std::max(40.0f, std::fabs(p3.x - p0.x) * 0.5f);
                dl->AddBezierCubic(p0, ImVec2(p0.x + d, p0.y), ImVec2(p3.x - d, p3.y), p3,
                                   pinTypeColor(start->type, 0.95f), 3.0f);
            }

            if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
            {
                if (hovered_pin && hovered_pin->is_output != graph_drag_is_output_ &&
                    hovered_pin->node_id != graph_drag_node_)
                {
                    const uint32_t out_n = graph_drag_is_output_ ? graph_drag_node_ : hovered_pin->node_id;
                    const uint32_t out_p = graph_drag_is_output_ ? graph_drag_pin_ : hovered_pin->slot_index;
                    const uint32_t in_n = graph_drag_is_output_ ? hovered_pin->node_id : graph_drag_node_;
                    const uint32_t in_p = graph_drag_is_output_ ? hovered_pin->slot_index : graph_drag_pin_;
                    std::string lerr;
                    if (pg.addLink(out_n, out_p, in_n, in_p, &lerr))
                    {
                        pg.compile();
                        graph_editor_status_ = "Connected wire -> DAG recompiled";
                    }
                    else
                    {
                        graph_editor_status_ = "Rejected link: " + lerr;
                    }
                }
                graph_dragging_link_ = false;
            }
        }

        if (node_to_delete != 0)
        {
            pg.removeNode(node_to_delete);
            pg.compile();
            if (graph_selected_node_ == node_to_delete) graph_selected_node_ = 0;
            graph_editor_status_ = "Removed node & updated DAG";
        }
        if (graph_dirty) pg.compile();

        dl->PopClipRect();
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        // Accept Drag-and-Drop from Component Palette onto the Canvas Child Window
        if (ImGui::BeginDragDropTarget())
        {
            if (const ImGuiPayload *payload = ImGui::AcceptDragDropPayload("GENESIS_GRAPH_NODE_KIND"))
            {
                if (payload->DataSize == sizeof(int))
                {
                    const auto kind = (Render::GraphNodeKind)(*(const int *)payload->Data);
                    const Render::GraphNodeSpec &spec = Render::PipelineGraph::nodeSpec(kind);
                    const float drop_x = io.MousePos.x - origin.x - node_w * 0.5f;
                    const float drop_y = io.MousePos.y - origin.y - header_h * 0.5f;
                    graph_selected_node_ = pg.addNode(kind, Math::Vec2(drop_x, drop_y));
                    pg.compile();
                    graph_editor_status_ = std::string("Dropped '") + spec.display_name + "' onto canvas";
                }
            }
            ImGui::EndDragDropTarget();
        }

        ImGui::SameLine();

        // =====================================================================
        // Right Column: Selected Node Property Inspector
        // =====================================================================
        ImGui::BeginChild("##graph_inspector", ImVec2(inspector_w, avail_h), true);
        ImGui::TextColored(ImVec4(0.58f, 0.84f, 1.0f, 1.0f), "Node Inspector:");
        ImGui::Separator();

        if (Render::GraphNode *sel = pg.findNode(graph_selected_node_))
        {
            const Render::GraphNodeSpec &spec = Render::PipelineGraph::nodeSpec(sel->kind);
            ImGui::Text("%s (#%u)", sel->title.c_str(), sel->id);
            ImGui::TextDisabled("Category: %s | %s", spec.category,
                                sel->live ? "LIVE" : "CULLED (Unconnected)");

            if (sel->kind != Render::GraphNodeKind::ViewportOutput)
            {
                if (ImGui::Checkbox("Node Enabled", &sel->enabled))
                {
                    pg.markDirty();
                    pg.compile();
                }
            }

            ImGui::Spacing();
            switch (sel->kind)
            {
            case Render::GraphNodeKind::DirectionalShadow:
                ImGui::SliderFloat("Strength", &sel->params.x, 0.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("PCF Radius", &sel->params.y, 0.5f, 4.0f, "%.2f px");
                ImGui::SliderFloat("Bias (x1e-3)", &sel->params.z, 0.1f, 5.0f, "%.2f");
                ImGui::SliderFloat("Normal Bias", &sel->params.w, 0.0f, 0.1f, "%.3f");
                break;
            case Render::GraphNodeKind::ScenePass:
            {
                const char *smodes[] = {"Cook-Torrance PBR", "Blinn-Phong", "Unlit"};
                if (ImGui::Combo("Shading", &sel->mode, smodes, 3)) pg.markDirty();
                bool sky = sel->params.x > 0.5f;
                bool ibl = sel->params.z > 0.5f;
                if (ImGui::Checkbox("Draw Skybox", &sky)) sel->params.x = sky ? 1.0f : 0.0f;
                ImGui::SliderFloat("Env Scale", &sel->params.y, 0.0f, 3.0f, "%.2fx");
                if (ImGui::Checkbox("Use IBL", &ibl)) sel->params.z = ibl ? 1.0f : 0.0f;
                break;
            }
            case Render::GraphNodeKind::SSAO:
                ImGui::SliderFloat("Radius", &sel->params.x, 0.08f, 2.0f, "%.2f");
                ImGui::SliderFloat("Intensity", &sel->params.y, 0.0f, 3.0f, "%.2f");
                ImGui::SliderFloat("Power", &sel->params.z, 0.5f, 4.0f, "%.2f");
                ImGui::SliderFloat("Blur Radius", &sel->params.w, 0.0f, 4.0f, "%.2f");
                break;
            case Render::GraphNodeKind::Bloom:
                ImGui::SliderFloat("Threshold", &sel->params.x, 0.1f, 3.0f, "%.2f");
                ImGui::SliderFloat("Soft Knee", &sel->params.y, 0.05f, 1.0f, "%.2f");
                ImGui::SliderFloat("Intensity", &sel->params.z, 0.0f, 2.0f, "%.2f");
                ImGui::SliderFloat("Scatter", &sel->params.w, 0.2f, 3.0f, "%.2f");
                break;
            case Render::GraphNodeKind::HdrComposite:
            {
                const char *tmodes[] = {"None", "Reinhard", "ACES Filmic"};
                ImGui::Combo("Tonemap", &sel->mode, tmodes, 3);
                ImGui::SliderFloat("Exposure", &sel->params.x, 0.2f, 3.0f, "%.2f");
                ImGui::SliderFloat("Bloom Weight", &sel->params.y, 0.0f, 2.0f, "%.2f");
                ImGui::SliderFloat("AO Weight", &sel->params.z, 0.0f, 1.5f, "%.2f");
                ImGui::SliderFloat("Vignette", &sel->params.w, 0.0f, 1.0f, "%.2f");
                break;
            }
            case Render::GraphNodeKind::GaussianBlur:
                ImGui::SliderFloat("Amount", &sel->params.x, 0.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Radius", &sel->params.y, 0.5f, 6.0f, "%.2f");
                break;
            case Render::GraphNodeKind::SobelEdge:
                ImGui::SliderFloat("Mix", &sel->params.x, 0.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Edge Gain", &sel->params.y, 0.2f, 4.0f, "%.2f");
                ImGui::ColorEdit3("Edge Neon", &sel->tint.r);
                break;
            case Render::GraphNodeKind::ChromaticAberration:
                ImGui::SliderFloat("Mix", &sel->params.x, 0.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("RGB Shift", &sel->params.y, 0.0f, 8.0f, "%.2f px");
                break;
            case Render::GraphNodeKind::ColorGrade:
            {
                const char *gmodes[] = {"Color Tint", "Sepia", "Grayscale", "Invert"};
                ImGui::Combo("Grade Mode", &sel->mode, gmodes, 4);
                ImGui::SliderFloat("Strength", &sel->params.x, 0.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Saturation", &sel->params.y, 0.0f, 2.0f, "%.2f");
                ImGui::SliderFloat("Vignette", &sel->params.z, 0.0f, 1.0f, "%.2f");
                ImGui::ColorEdit3("Tint", &sel->tint.r);
                break;
            }
            case Render::GraphNodeKind::StylizedFX:
            {
                const char *fmodes[] = {"Pixelate", "Posterize", "CRT Scanline"};
                ImGui::Combo("FX Style", &sel->mode, fmodes, 3);
                ImGui::SliderFloat("Mix", &sel->params.x, 0.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Scale / Steps", &sel->params.y, 2.0f, 16.0f, "%.1f");
                break;
            }
            case Render::GraphNodeKind::TwoWayBlend:
            {
                const char *bmodes[] = {"Split-Screen Wipe", "Crossfade", "Additive Glow", "Multiply"};
                ImGui::Combo("Blend Mode", &sel->mode, bmodes, 4);
                ImGui::SliderFloat("Split / Factor", &sel->params.x, 0.0f, 1.0f, "%.2f");
                bool div = sel->params.y > 0.05f;
                if (ImGui::Checkbox("Show Split Line", &div)) sel->params.y = div ? 2.5f : 0.0f;
                break;
            }
            default:
                ImGui::TextDisabled("Final viewport presentation sink.");
                break;
            }

            if (!spec.inputs.empty())
            {
                ImGui::Separator();
                ImGui::TextDisabled("Inputs (Right-click pin to unwire):");
                for (uint32_t pi = 0; pi < (uint32_t)spec.inputs.size(); ++pi)
                {
                    const auto *lnk = pg.findInputLink(sel->id, pi);
                    const auto *src_n = lnk ? pg.findNode(lnk->from_node) : nullptr;
                    ImGui::BulletText("%s <- %s", spec.inputs[pi].name,
                                      src_n ? src_n->title.c_str() : "(unconnected)");
                }
            }
        }
        else
        {
            ImGui::TextDisabled("Click any node on the canvas to inspect & tune its parameters.");
        }

        ImGui::Separator();
        ImGui::InputText("Graph File", graph_io_path_, sizeof(graph_io_path_));
        ImGui::EndChild();

        ImGui::End();
    }

} // namespace Demo
