/*
 * Genesis Render - AI Native Conversational Scene Asset Generator implementation
 */
#include "ai/ai_scene_generator.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "resource/resource_types.hpp"

#include "external/json.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace Genesis
{
    namespace AI
    {
        using Json = nlohmann::json;

        namespace
        {
            std::string toLower(std::string s)
            {
                for (char &c : s) c = (char)std::tolower((unsigned char)c);
                return s;
            }

            bool containsAny(const std::string &haystack_lower, const std::string &raw_text,
                             std::initializer_list<const char *> keywords)
            {
                for (const char *kw : keywords)
                {
                    if (!kw || !kw[0]) continue;
                    std::string kl = toLower(kw);
                    if (haystack_lower.find(kl) != std::string::npos ||
                        raw_text.find(kw) != std::string::npos)
                    {
                        return true;
                    }
                }
                return false;
            }

            std::vector<std::string> discoverModelAssets(const std::string &asset_root)
            {
                std::vector<std::string> found;
                std::error_code ec;
                const std::filesystem::path models_dir = std::filesystem::path(asset_root) / "models";
                if (std::filesystem::exists(models_dir, ec) && std::filesystem::is_directory(models_dir, ec))
                {
                    for (const auto &entry : std::filesystem::directory_iterator(models_dir, ec))
                    {
                        if (!entry.is_regular_file(ec)) continue;
                        const std::string fname = entry.path().filename().string();
                        if (ResourceIO::isSupportedModelFile(fname))
                            found.push_back("models/" + fname);
                    }
                }
                std::sort(found.begin(), found.end());
                return found;
            }

            std::string makeSafeSlug(const std::string &input)
            {
                std::string slug;
                for (unsigned char c : input)
                {
                    if (std::isalnum(c)) slug.push_back((char)std::tolower(c));
                    else if ((c == ' ' || c == '-' || c == '_') && !slug.empty() && slug.back() != '_')
                        slug.push_back('_');
                    if (slug.size() >= 28) break;
                }
                while (!slug.empty() && slug.back() == '_') slug.pop_back();
                if (slug.empty())
                {
                    if (input.find("跑车") != std::string::npos || input.find("超跑") != std::string::npos || input.find("汽车") != std::string::npos)
                        slug = "hypercar_showroom";
                    else if (input.find("机甲") != std::string::npos || input.find("机器人") != std::string::npos)
                        slug = "mecha_hangar";
                    else if (input.find("翡翠") != std::string::npos || input.find("圣殿") != std::string::npos || input.find("神庙") != std::string::npos)
                        slug = "jade_sanctuary";
                    else if (input.find("赛博") != std::string::npos || input.find("霓虹") != std::string::npos)
                        slug = "cyber_neon";
                    else if (input.find("雪") != std::string::npos || input.find("极光") != std::string::npos || input.find("冰") != std::string::npos)
                        slug = "aurora_ice";
                    else
                        slug = "ai_scene";
                }
                static std::atomic<uint32_t> s_seq{0};
                const uint32_t seq = s_seq.fetch_add(1, std::memory_order_relaxed);
                const auto now = std::chrono::steady_clock::now().time_since_epoch();
                const uint64_t us = (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(now).count();
                const size_t tid = std::hash<std::thread::id>{}(std::this_thread::get_id());
                const uint64_t salt = (us ^ (tid * 0x9e3779b97f4a7c15ull) ^ seq) % 100000000ull;
                char buf[112];
                std::snprintf(buf, sizeof(buf), "%s_%08llu.scene.json", slug.c_str(), (unsigned long long)salt);
                return std::string(buf);
            }

            std::string extractOutermostJsonObject(const std::string &raw)
            {
                // Strip ```json ... ``` fences if present, then locate balanced `{ ... }`.
                size_t start = raw.find('{');
                if (start == std::string::npos) return {};
                int depth = 0;
                bool in_str = false;
                bool escape = false;
                for (size_t i = start; i < raw.size(); ++i)
                {
                    const char c = raw[i];
                    if (in_str)
                    {
                        if (escape) escape = false;
                        else if (c == '\\') escape = true;
                        else if (c == '"') in_str = false;
                        continue;
                    }
                    if (c == '"') { in_str = true; continue; }
                    if (c == '{') ++depth;
                    else if (c == '}')
                    {
                        --depth;
                        if (depth == 0)
                            return raw.substr(start, i - start + 1);
                    }
                }
                return {};
            }

            std::string pickFallbackModel(const std::string &hint, const std::vector<std::string> &available)
            {
                if (available.empty()) return {};
                const std::string hl = toLower(hint);
                auto hasFile = [&](const char *rel) -> bool
                {
                    return std::find(available.begin(), available.end(), rel) != available.end();
                };
                if ((hl.find("car") != std::string::npos || hl.find("bugatti") != std::string::npos ||
                     hl.find("bugadi") != std::string::npos) && hasFile("models/bugadi.glb"))
                    return "models/bugadi.glb";
                if ((hl.find("gtr") != std::string::npos || hl.find("sport") != std::string::npos) &&
                    hasFile("models/gtr.glb"))
                    return "models/gtr.glb";
                if ((hl.find("mech") != std::string::npos || hl.find("eva") != std::string::npos ||
                     hl.find("robot") != std::string::npos) && hasFile("models/eva-0.glb"))
                    return "models/eva-0.glb";
                if ((hl.find("human") != std::string::npos || hl.find("char") != std::string::npos ||
                     hl.find("person") != std::string::npos) && hasFile("models/genesis_humanoid.glb"))
                    return "models/genesis_humanoid.glb";
                if (hasFile("models/webgpu_validation.glb"))
                    return "models/webgpu_validation.glb";
                return available.front();
            }
        } // namespace

        AiSceneGenerator::AiSceneGenerator() = default;

        AiSceneGenerator::~AiSceneGenerator()
        {
            waitIdle();
        }

        void AiSceneGenerator::waitIdle()
        {
            if (worker_.joinable()) worker_.join();
            busy_.store(false);
        }

        void AiSceneGenerator::setProgressMessage(const std::string &msg)
        {
            std::lock_guard<std::mutex> lock(result_mutex_);
            progress_message_ = msg;
        }

        std::string AiSceneGenerator::progressMessage() const
        {
            std::lock_guard<std::mutex> lock(result_mutex_);
            return progress_message_;
        }

        std::string AiSceneGenerator::buildSystemPrompt(const std::string &asset_root)
        {
            const std::vector<std::string> models = discoverModelAssets(asset_root);
            std::ostringstream oss;
            oss << "You are the Genesis-Render v2 AI Native Scene Architect.\n"
                << "Convert the user's scene description into a SINGLE valid JSON object conforming to the Genesis `.scene.json` Schema v2.\n"
                << "Output ONLY the raw JSON object (no markdown prose outside JSON).\n\n"
                << "### Available Local 3D Model Assets (relative to asset_root):\n";
            if (models.empty())
            {
                oss << "- Procedural shapes only: sphere, box, plane, torus\n";
            }
            else
            {
                for (const std::string &m : models)
                {
                    oss << "- \"" << m << "\"";
                    if (m == "models/bugadi.glb") oss << " (hypercar / sports car)";
                    else if (m == "models/gtr.glb") oss << " (GT-R racing coupe)";
                    else if (m == "models/eva-0.glb") oss << " (sci-fi mecha / giant robot)";
                    else if (m == "models/genesis_humanoid.glb") oss << " (rigged humanoid character)";
                    else if (m == "models/genesis_torus.gltf") oss << " (sculpted torus)";
                    oss << "\n";
                }
                oss << "IMPORTANT: Whenever using `{\"model\": \"models/...\"}`, include `\"auto_normalize_size\": 3.0` (range 1.6..4.5) and `\"ground_align\": true` so external GLB bounds automatically fit and sit cleanly on y=0!\n\n";
            }

            oss << "### Available Procedural Meshes:\n"
                << "`{\"kind\": \"plane\"|\"box\"|\"sphere\"|\"torus\", \"size\": 1.0, \"detail\": 48}`\n\n"
                << "### Genesis `.scene.json` Schema v2 Specification:\n"
                << "{\n"
                << "  \"name\": \"Scene Title\",\n"
                << "  \"summary\": \"One concise sentence (in the user's language) describing what you built.\",\n"
                << "  \"render\": {\n"
                << "    \"tonemap\": \"aces\",\n"
                << "    \"exposure\": 1.15,\n"
                << "    \"gamma\": 2.2,\n"
                << "    \"saturation\": 1.06,\n"
                << "    \"vignette\": 0.12,\n"
                << "    \"ambient\": [0.03, 0.04, 0.06, 1.0],\n"
                << "    \"ambient_intensity\": 1.0,\n"
                << "    \"sky_tint\": [0.28, 0.48, 0.88, 1.0],\n"
                << "    \"ground_tint\": [0.08, 0.08, 0.10, 1.0],\n"
                << "    \"env_intensity\": 1.15,\n"
                << "    \"skybox\": true,\n"
                << "    \"ibl\": true,\n"
                << "    \"framegraph\": true,\n"
                << "    \"shadows\": true,\n"
                << "    \"ssao\": true,\n"
                << "    \"bloom\": true,\n"
                << "    \"bloom_intensity\": 0.55\n"
                << "  },\n"
                << "  \"environment\": { \"intensity\": 1.15, \"skybox\": true, \"ibl\": true, \"rotation\": 25.0 },\n"
                << "  \"physics\": { \"enabled\": true, \"gravity\": [0.0, -9.81, 0.0] },\n"
                << "  \"materials\": [\n"
                << "    {\n"
                << "      \"name\": \"MatName\",\n"
                << "      \"shading\": \"cook_torrance\" | \"subsurface\" | \"cloth\" | \"unlit\",\n"
                << "      \"base_color\": [r, g, b, 1.0],\n"
                << "      \"metallic\": 0.0..1.0,\n"
                << "      \"roughness\": 0.04..1.0,\n"
                << "      \"emissive\": [r, g, b, 1.0],\n"
                << "      \"emissive_strength\": 0.0..6.0,\n"
                << "      \"subsurface\": 0.0..1.0,\n"
                << "      \"sheen\": 0.0..1.0\n"
                << "    }\n"
                << "  ],\n"
                << "  \"entities\": [\n"
                << "    {\n"
                << "      \"name\": \"MainCamera\",\n"
                << "      \"transform\": { \"position\": [0.0, 2.8, 8.8] },\n"
                << "      \"components\": {\n"
                << "        \"camera\": { \"fov\": 46.0, \"near\": 0.05, \"far\": 300.0, \"active\": true },\n"
                << "        \"controller\": { \"mode\": \"orbit\", \"target\": [0.0, 1.0, 0.0], \"distance\": 9.0, \"yaw\": 22.0, \"pitch\": 18.0 }\n"
                << "      }\n"
                << "    },\n"
                << "    {\n"
                << "      \"name\": \"Sun\",\n"
                << "      \"transform\": { \"euler\": [-45.0, 35.0, 0.0] },\n"
                << "      \"components\": { \"light\": { \"type\": \"directional\", \"intensity\": 3.8, \"color\": [1.0, 0.95, 0.88, 1.0] } }\n"
                << "    },\n"
                << "    {\n"
                << "      \"name\": \"Ground\",\n"
                << "      \"transform\": { \"position\": [0.0, 0.0, 0.0] },\n"
                << "      \"mesh\": { \"kind\": \"plane\", \"size\": 36.0, \"detail\": 1 },\n"
                << "      \"material\": \"GroundMat\",\n"
                << "      \"components\": {\n"
                << "        \"rigidbody\": { \"type\": \"static\" },\n"
                << "        \"collider\": { \"shape\": \"plane\" }\n"
                << "      }\n"
                << "    },\n"
                << "    {\n"
                << "      \"name\": \"FX_Emitter\",\n"
                << "      \"transform\": { \"position\": [0.0, 0.2, 0.0] },\n"
                << "      \"components\": {\n"
                << "        \"particle_emitter\": {\n"
                << "          \"preset\": \"Fire\" | \"Magic\" | \"Snow\" | \"Sparks\" | \"Fountain\" | \"Smoke\",\n"
                << "          \"capacity\": 1200,\n"
                << "          \"emission_rate\": 140.0,\n"
                << "          \"base_size\": 0.16,\n"
                << "          \"additive\": true,\n"
                << "          \"start_color\": [1.0, 0.7, 0.2, 0.95],\n"
                << "          \"end_color\": [1.0, 0.15, 0.05, 0.0]\n"
                << "        }\n"
                << "      }\n"
                << "    }\n"
                << "  ]\n"
                << "}\n\n"
                << "### Inline Lua Animation Rules (optional `components.script`):\n"
                << "ONLY use the sandboxed `genesis.*` Lua functions:\n"
                << "`{\"language\": \"lua\", \"code\": \"local t=0\\nfunction tick(dt, id) t=t+dt; genesis.rotate(id, 0, 24*dt, 0) end\"}`\n"
                << "(Do NOT attach rotation scripts to entities using `auto_normalize_size` if off-center, or use gentle y-axis spin; never call undefined globals).\n"
                << "Compose rich, artistic 3D scenes with 10-24 entities, balanced key/rim/fill lighting, rich PBR materials, 3D labels (`components.text`), and atmospheric 3D particle emitters!\n";
            return oss.str();
        }

        bool AiSceneGenerator::extractAndSanitizeSceneJson(const std::string &raw_text,
                                                           const std::string &asset_root,
                                                           std::string &clean_json_out,
                                                           std::string &scene_name_out,
                                                           size_t &entities_out,
                                                           size_t &materials_out,
                                                           std::string *error_out,
                                                           std::string *summary_out)
        {
            const std::string extracted = extractOutermostJsonObject(raw_text);
            if (extracted.empty())
            {
                if (error_out) *error_out = "LLM response did not contain a JSON object";
                return false;
            }

            Json doc;
            try
            {
                doc = Json::parse(extracted);
            }
            catch (const std::exception &ex)
            {
                if (error_out) *error_out = std::string("Scene JSON parse error: ") + ex.what();
                return false;
            }
            if (!doc.is_object())
            {
                if (error_out) *error_out = "Root JSON value is not an object";
                return false;
            }

            if (!doc.contains("name") || !doc["name"].is_string() || doc["name"].get<std::string>().empty())
                doc["name"] = "AI Generated Scene";
            scene_name_out = doc["name"].get<std::string>();

            // Ensure high-quality FrameGraph + IBL defaults if omitted
            if (!doc.contains("render") || !doc["render"].is_object())
                doc["render"] = Json::object();
            Json &rj = doc["render"];
            if (!rj.contains("tonemap")) rj["tonemap"] = "aces";
            if (!rj.contains("exposure")) rj["exposure"] = 1.15f;
            if (!rj.contains("skybox")) rj["skybox"] = true;
            if (!rj.contains("ibl")) rj["ibl"] = true;
            if (!rj.contains("framegraph")) rj["framegraph"] = true;
            if (!rj.contains("shadows")) rj["shadows"] = true;
            if (!rj.contains("ssao")) rj["ssao"] = true;
            if (!rj.contains("bloom")) rj["bloom"] = true;

            if (!doc.contains("environment") || !doc["environment"].is_object())
            {
                doc["environment"] = Json{{"intensity", 1.15f}, {"skybox", true}, {"ibl", true}, {"rotation", 25.0f}};
            }

            if (!doc.contains("materials") || !doc["materials"].is_array())
                doc["materials"] = Json::array();
            if (!doc.contains("entities") || !doc["entities"].is_array())
                doc["entities"] = Json::array();

            const std::vector<std::string> available_models = discoverModelAssets(asset_root);

            bool has_camera = false;
            bool has_light = false;
            for (Json &ent : doc["entities"])
            {
                if (!ent.is_object()) continue;
                if (ent.contains("components") && ent["components"].is_object())
                {
                    const Json &c = ent["components"];
                    if (c.contains("camera")) has_camera = true;
                    if (c.contains("light")) has_light = true;
                }
                if (ent.contains("mesh") && ent["mesh"].is_object() && ent["mesh"].contains("model") &&
                    ent["mesh"]["model"].is_string())
                {
                    const std::string mrel = ent["mesh"]["model"].get<std::string>();
                    const std::string full = (mrel.size() > 0 && mrel[0] == '/')
                                                 ? mrel
                                                 : ResourceIO::joinPath(asset_root, mrel);
                    if (!ResourceIO::fileExists(full))
                    {
                        const std::string replacement = pickFallbackModel(mrel, available_models);
                        if (!replacement.empty())
                        {
                            GEN_LOG_WARN("[AI] Replaced missing model '%s' -> '%s'",
                                         mrel.c_str(), replacement.c_str());
                            ent["mesh"]["model"] = replacement;
                            if (!ent["mesh"].contains("auto_normalize_size"))
                                ent["mesh"]["auto_normalize_size"] = 2.8f;
                            ent["mesh"]["ground_align"] = true;
                        }
                        else
                        {
                            ent["mesh"] = Json{{"kind", "sphere"}, {"size", 1.2f}, {"detail", 48}};
                        }
                    }
                    else if (!ent["mesh"].contains("auto_normalize_size"))
                    {
                        // Protect against unscaled raw centimeter/millimeter GLBs
                        ent["mesh"]["auto_normalize_size"] = 3.0f;
                        if (!ent["mesh"].contains("ground_align"))
                            ent["mesh"]["ground_align"] = true;
                    }
                }
            }

            if (!has_camera)
            {
                doc["entities"].insert(doc["entities"].begin(), Json{
                    {"name", "MainCamera"},
                    {"transform", {{"position", {0.0f, 3.0f, 9.2f}}}},
                    {"components", {
                        {"camera", {{"fov", 46.0f}, {"near", 0.05f}, {"far", 300.0f}, {"active", true}}},
                        {"controller", {{"mode", "orbit"}, {"target", {0.0f, 1.0f, 0.0f}}, {"distance", 9.5f}, {"yaw", 20.0f}, {"pitch", 18.0f}}}
                    }}
                });
            }
            if (!has_light)
            {
                doc["entities"].push_back(Json{
                    {"name", "Sun"},
                    {"transform", {{"euler", {-45.0f, 35.0f, 0.0f}}}},
                    {"components", {
                        {"light", {{"type", "directional"}, {"intensity", 3.8f}, {"color", {1.0f, 0.95f, 0.88f, 1.0f}}}}
                    }}
                });
            }

            if (summary_out)
            {
                if (doc.contains("summary") && doc["summary"].is_string())
                    *summary_out = doc["summary"].get<std::string>();
                else
                    summary_out->clear();
            }
            entities_out = doc["entities"].size();
            materials_out = doc["materials"].size();
            clean_json_out = doc.dump(2);
            return true;
        }

        std::string AiSceneGenerator::synthesizeSemanticSceneJson(const std::string &prompt,
                                                                  const std::string &asset_root,
                                                                  const std::string &existing_scene_json,
                                                                  const std::string &forced_hero_model)
        {
            const std::string pl = toLower(prompt);
            const std::vector<std::string> models = discoverModelAssets(asset_root);
            auto hasModel = [&](const char *rel) -> bool
            {
                return std::find(models.begin(), models.end(), rel) != models.end();
            };

            // Support incremental refinement when existing_scene_json is provided
            const bool is_append = !existing_scene_json.empty() &&
                containsAny(pl, prompt, {"add", "more", "plus", "append", "再加", "添加", "增加", "加上", "修改", "改成"});
            if (is_append)
            {
                try
                {
                    Json doc = Json::parse(existing_scene_json);
                    if (doc.is_object() && doc.contains("entities") && doc["entities"].is_array())
                    {
                        if (containsAny(pl, prompt, {"snow", "blizzard", "雪", "暴风雪", "飘雪"}))
                        {
                            doc["entities"].push_back(Json{
                                {"name", "AI_Snowfall"},
                                {"transform", {{"position", {0.0f, 7.5f, 0.0f}}}},
                                {"components", {{"particle_emitter", {
                                    {"preset", "Snow"}, {"capacity", 1800}, {"emission_rate", 220.0f},
                                    {"shape", "box"}, {"shape_extents", {8.0f, 0.5f, 8.0f}}, {"base_size", 0.11f}
                                }}}}
                            });
                        }
                        if (containsAny(pl, prompt, {"fire", "flame", "bonfire", "火", "篝火", "火焰"}))
                        {
                            doc["entities"].push_back(Json{
                                {"name", "AI_AddedFire"},
                                {"transform", {{"position", {0.0f, 0.2f, 2.2f}}}},
                                {"components", {{"particle_emitter", {
                                    {"preset", "Fire"}, {"capacity", 1200}, {"emission_rate", 160.0f}, {"additive", true}
                                }}}}
                            });
                        }
                        if (containsAny(pl, prompt, {"magic", "portal", "neon", "魔法", "霓虹", "粒子", "能量"}))
                        {
                            doc["entities"].push_back(Json{
                                {"name", "AI_MagicAura"},
                                {"transform", {{"position", {0.0f, 1.2f, 0.0f}}}},
                                {"components", {{"particle_emitter", {
                                    {"preset", "Magic"}, {"capacity", 1400}, {"emission_rate", 180.0f}, {"additive", true}
                                }}}}
                            });
                        }
                        if (containsAny(pl, prompt, {"night", "dark", "cyber", "夜晚", "暗夜", "赛博"}))
                        {
                            doc["render"]["sky_tint"] = {0.05f, 0.08f, 0.22f, 1.0f};
                            doc["render"]["exposure"] = 1.25f;
                            doc["render"]["bloom_intensity"] = 0.85f;
                        }
                        if (containsAny(pl, prompt, {"purple", "violet", "紫", "聚光灯", "light", "灯"}))
                        {
                            doc["entities"].push_back(Json{
                                {"name", "AI_AccentLight_L"},
                                {"transform", {{"position", {-3.8f, 3.2f, 2.5f}}}},
                                {"components", {{"light", {
                                    {"type", "point"}, {"intensity", 24.0f}, {"range", 18.0f},
                                    {"color", {0.75f, 0.22f, 1.0f, 1.0f}}
                                }}}}
                            });
                            doc["entities"].push_back(Json{
                                {"name", "AI_AccentLight_R"},
                                {"transform", {{"position", {3.8f, 3.2f, 2.5f}}}},
                                {"components", {{"light", {
                                    {"type", "point"}, {"intensity", 24.0f}, {"range", 18.0f},
                                    {"color", {0.15f, 0.85f, 1.0f, 1.0f}}
                                }}}}
                            });
                        }
                        doc["summary"] = "已在当前场景基础上增量融合您描述的新元素并实时刷新渲染资产。";
                        return doc.dump(2);
                    }
                }
                catch (...)
                {
                }
            }

            // Determine theme & palette from prompt
            const bool cyber = containsAny(pl, prompt, {"cyber", "neon", "sci-fi", "future", "night", "赛博", "霓虹", "未来", "科幻", "夜景", "雨夜"});
            const bool fire_camp = containsAny(pl, prompt, {"fire", "camp", "volcano", "lava", "dragon", "篝火", "火焰", "熔岩", "营地", "火山"});
            const bool snow_ice = containsAny(pl, prompt, {"snow", "ice", "winter", "arctic", "frozen", "冰", "雪", "凛冬", "极地", "水晶"});
            const bool sunset = containsAny(pl, prompt, {"sunset", "golden", "temple", "desert", "dusk", "日落", "黄昏", "夕阳", "神庙", "黄金", "圣殿"});
            const bool physics_lab = containsAny(pl, prompt, {"physics", "bounce", "drop", "gravity", "fall", "物理", "弹跳", "下落", "重力", "碰撞"});

            const bool want_car = containsAny(pl, prompt, {"car", "bugatti", "bugadi", "gtr", "vehicle", "showroom", "跑车", "超跑", "布加迪", "汽车", "展厅", "赛车"});
            const bool want_mech = containsAny(pl, prompt, {"mech", "eva", "robot", "gundam", "armor", "机甲", "机器人", "零号机", "战士"});
            const bool want_human = containsAny(pl, prompt, {"human", "character", "guard", "dancer", "person", "人形", "角色", "守卫", "人物"});

            std::string title = "AI Studio Scene";
            if (cyber && want_car) title = "Cyberpunk Neon Hypercar Showroom";
            else if (want_mech) title = "Sci-Fi Mecha Hangar Bay";
            else if (fire_camp) title = "Mystic Bonfire Sanctuary";
            else if (snow_ice) title = "Crystalline Winter Citadel";
            else if (sunset) title = "Golden Hour Monument Plaza";
            else if (physics_lab) title = "PBR Physics Drop Arena";
            else if (cyber) title = "Neon Synthwave Citadel";
            else title = "Genesis AI Bespoke Showcase";

            Json sky_tint = {0.30f, 0.52f, 0.92f, 1.0f};
            Json ground_tint = {0.09f, 0.09f, 0.11f, 1.0f};
            Json sun_color = {1.0f, 0.96f, 0.90f, 1.0f};
            float sun_intensity = 3.8f;
            float bloom_intensity = 0.58f;
            float exposure = 1.15f;
            Json ground_albedo = {0.20f, 0.22f, 0.26f, 1.0f};
            float ground_rough = 0.32f;
            float ground_metal = 0.55f;
            Json accent_a = {0.12f, 0.85f, 1.0f, 1.0f};
            Json accent_b = {1.0f, 0.22f, 0.72f, 1.0f};
            std::string particle_preset = "Magic";

            if (cyber)
            {
                sky_tint = {0.04f, 0.07f, 0.20f, 1.0f};
                ground_tint = {0.03f, 0.03f, 0.07f, 1.0f};
                sun_color = {0.55f, 0.68f, 1.0f, 1.0f};
                sun_intensity = 1.8f;
                bloom_intensity = 0.82f;
                exposure = 1.22f;
                ground_albedo = {0.10f, 0.11f, 0.15f, 1.0f};
                ground_rough = 0.16f; // wet reflective asphalt
                ground_metal = 0.80f;
                accent_a = {0.08f, 0.92f, 1.0f, 1.0f};
                accent_b = {1.0f, 0.15f, 0.68f, 1.0f};
                particle_preset = "Sparks";
            }
            else if (fire_camp)
            {
                sky_tint = {0.07f, 0.05f, 0.12f, 1.0f};
                ground_tint = {0.08f, 0.05f, 0.04f, 1.0f};
                sun_color = {0.65f, 0.72f, 0.95f, 1.0f};
                sun_intensity = 1.2f;
                bloom_intensity = 0.78f;
                ground_albedo = {0.18f, 0.14f, 0.11f, 1.0f};
                ground_rough = 0.82f;
                ground_metal = 0.05f;
                accent_a = {1.0f, 0.52f, 0.12f, 1.0f};
                accent_b = {1.0f, 0.22f, 0.06f, 1.0f};
                particle_preset = "Fire";
            }
            else if (snow_ice)
            {
                sky_tint = {0.52f, 0.74f, 0.98f, 1.0f};
                ground_tint = {0.35f, 0.42f, 0.52f, 1.0f};
                sun_color = {0.92f, 0.97f, 1.0f, 1.0f};
                sun_intensity = 4.2f;
                bloom_intensity = 0.52f;
                ground_albedo = {0.84f, 0.90f, 0.96f, 1.0f};
                ground_rough = 0.25f;
                ground_metal = 0.15f;
                accent_a = {0.35f, 0.82f, 1.0f, 1.0f};
                accent_b = {0.55f, 0.65f, 1.0f, 1.0f};
                particle_preset = "Snow";
            }
            else if (sunset)
            {
                sky_tint = {0.96f, 0.48f, 0.22f, 1.0f};
                ground_tint = {0.22f, 0.12f, 0.08f, 1.0f};
                sun_color = {1.0f, 0.72f, 0.38f, 1.0f};
                sun_intensity = 4.6f;
                bloom_intensity = 0.68f;
                ground_albedo = {0.42f, 0.34f, 0.26f, 1.0f};
                ground_rough = 0.42f;
                ground_metal = 0.25f;
                accent_a = {1.0f, 0.68f, 0.22f, 1.0f};
                accent_b = {0.95f, 0.32f, 0.25f, 1.0f};
                particle_preset = "Magic";
            }

            Json doc;
            doc["name"] = title;
            doc["version"] = 2;
            doc["summary"] = "已为您生成完整场景资产《" + title + "》，包含定制 PBR 材质组、FrameGraph 阴影/SSAO/Bloom 光影管线、3D 粒子系统与动态脚本实体。";
            doc["render"] = Json{
                {"tonemap", "aces"},
                {"shading", "cook_torrance"},
                {"exposure", exposure},
                {"gamma", 2.2f},
                {"saturation", 1.08f},
                {"vignette", 0.14f},
                {"ambient", {0.035f, 0.04f, 0.055f, 1.0f}},
                {"ambient_intensity", 1.05f},
                {"sky_tint", sky_tint},
                {"ground_tint", ground_tint},
                {"env_intensity", cyber || fire_camp ? 0.85f : 1.25f},
                {"skybox", true},
                {"ibl", true},
                {"framegraph", true},
                {"shadows", true},
                {"shadow_strength", 0.85f},
                {"ssao", true},
                {"ssao_intensity", 1.55f},
                {"bloom", true},
                {"bloom_intensity", bloom_intensity},
                {"bloom_threshold", 0.92f}
            };
            doc["environment"] = Json{
                {"hdr", "textures/sky_equirect.hdr"},
                {"intensity", cyber || fire_camp ? 0.85f : 1.25f},
                {"skybox", true},
                {"ibl", true},
                {"rotation", sunset ? 145.0f : 28.0f}
            };
            doc["physics"] = Json{
                {"enabled", true},
                {"gravity", {0.0f, -9.81f, 0.0f}}
            };

            Json materials = Json::array({
                Json{{"name", "AI_Ground"}, {"shading", "cook_torrance"}, {"base_color", ground_albedo},
                     {"metallic", ground_metal}, {"roughness", ground_rough},
                     {"uv_scale", {8.0f, 8.0f}},
                     {"textures", {{"base_color", "textures/checker_albedo.png"}, {"normal", "textures/panel_normal.png"}}}},
                Json{{"name", "AI_Gold"}, {"shading", "cook_torrance"},
                     {"base_color", {1.0f, 0.78f, 0.32f, 1.0f}}, {"metallic", 1.0f}, {"roughness", 0.16f}},
                Json{{"name", "AI_Chrome"}, {"shading", "cook_torrance"},
                     {"base_color", {0.94f, 0.96f, 0.99f, 1.0f}}, {"metallic", 1.0f}, {"roughness", 0.07f}},
                Json{{"name", "AI_JadeSSS"}, {"shading", "subsurface"},
                     {"base_color", snow_ice ? Json{0.55f, 0.88f, 0.98f, 1.0f} : Json{0.22f, 0.82f, 0.58f, 1.0f}},
                     {"metallic", 0.0f}, {"roughness", 0.28f}, {"subsurface", 0.88f},
                     {"subsurface_color", {0.35f, 0.95f, 0.75f, 1.0f}}, {"thickness", 1.2f}},
                Json{{"name", "AI_Velvet"}, {"shading", "cloth"},
                     {"base_color", {0.52f, 0.10f, 0.24f, 1.0f}}, {"metallic", 0.0f}, {"roughness", 0.78f},
                     {"sheen", 0.92f}, {"sheen_roughness", 0.65f}, {"sheen_color", {1.0f, 0.82f, 0.88f, 1.0f}}},
                Json{{"name", "AI_NeonA"}, {"shading", "unlit"},
                     {"base_color", accent_a}, {"emissive", accent_a}, {"emissive_strength", 3.4f}},
                Json{{"name", "AI_NeonB"}, {"shading", "unlit"},
                     {"base_color", accent_b}, {"emissive", accent_b}, {"emissive_strength", 3.2f}},
                Json{{"name", "AI_Pedestal"}, {"shading", "cook_torrance"},
                     {"base_color", {0.16f, 0.18f, 0.22f, 1.0f}}, {"metallic", 0.75f}, {"roughness", 0.24f}}
            });
            doc["materials"] = std::move(materials);

            Json entities = Json::array();
            entities.push_back(Json{
                {"name", "MainCamera"},
                {"transform", {{"position", {0.0f, 3.1f, 9.4f}}}},
                {"components", {
                    {"camera", {{"fov", 46.0f}, {"near", 0.05f}, {"far", 300.0f}, {"active", true}}},
                    {"controller", {{"mode", "orbit"}, {"target", {0.0f, 1.15f, 0.0f}}, {"distance", 9.6f}, {"yaw", 20.0f}, {"pitch", 17.0f}}}
                }}
            });
            entities.push_back(Json{
                {"name", "Sun"},
                {"transform", {{"euler", {sunset ? -22.0f : -46.0f, 36.0f, 0.0f}}}},
                {"components", {{"light", {{"type", "directional"}, {"intensity", sun_intensity}, {"color", sun_color}}}}}
            });
            entities.push_back(Json{
                {"name", "KeyLight_A"},
                {"transform", {{"position", {-4.2f, 2.8f, 3.2f}}}},
                {"components", {{"light", {{"type", "point"}, {"intensity", 22.0f}, {"range", 18.0f}, {"color", accent_a}}}}}
            });
            entities.push_back(Json{
                {"name", "RimLight_B"},
                {"transform", {{"position", {4.2f, 2.6f, -2.8f}}}},
                {"components", {{"light", {{"type", "point"}, {"intensity", 20.0f}, {"range", 18.0f}, {"color", accent_b}}}}}
            });
            entities.push_back(Json{
                {"name", "Ground"},
                {"transform", {{"position", {0.0f, 0.0f, 0.0f}}}},
                {"mesh", {{"kind", "plane"}, {"size", 42.0f}, {"detail", 1}}},
                {"material", "AI_Ground"},
                {"components", {{"rigidbody", {{"type", "static"}}}, {"collider", {{"shape", "plane"}}}}}
            });

            // Central stage pedestal + glowing ring
            entities.push_back(Json{
                {"name", "CenterStage"},
                {"transform", {{"position", {0.0f, 0.12f, 0.0f}}, {"scale", {3.8f, 0.24f, 3.8f}}}},
                {"mesh", {{"kind", "box"}, {"size", 1.0f}}},
                {"material", "AI_Pedestal"},
                {"components", {
                    {"rigidbody", {{"type", "static"}}},
                    {"collider", {{"shape", "box"}, {"half_extents", {0.5f, 0.5f, 0.5f}}}}
                }}
            });
            entities.push_back(Json{
                {"name", "EnergyHaloTorus"},
                {"transform", {{"position", {0.0f, 2.55f, -0.4f}}, {"euler", {90.0f, 0.0f, 0.0f}}}},
                {"mesh", {{"kind", "torus"}, {"size", 2.6f}, {"detail", 48}}},
                {"material", "AI_NeonA"},
                {"components", {{"script", {{"language", "lua"},
                    {"code", "function tick(dt, id) genesis.rotate(id, 18.0 * dt, 28.0 * dt, 0.0) end"}}}}}
            });

            // Hero centerpiece asset
            if (!forced_hero_model.empty())
            {
                entities.push_back(Json{
                    {"name", "Hero_External3D"},
                    {"transform", {{"position", {0.0f, 0.24f, 0.0f}}, {"euler", {0.0f, 18.0f, 0.0f}}}},
                    {"mesh", {{"model", forced_hero_model}, {"auto_normalize_size", 3.2f}, {"ground_align", true}}},
                    {"components", {{"text", {{"text", title}, {"size", 0.30f}, {"offset", {0.0f, 3.35f, 0.0f}}, {"color", accent_a}}}}}
                });
            }
            else if (want_mech && hasModel("models/eva-0.glb"))
            {
                entities.push_back(Json{
                    {"name", "Hero_Mecha_EVA0"},
                    {"transform", {{"position", {0.0f, 0.24f, 0.0f}}}},
                    {"mesh", {{"model", "models/eva-0.glb"}, {"auto_normalize_size", 3.4f}, {"ground_align", true}}},
                    {"components", {{"text", {{"text", "EVA-00 MECHA"}, {"size", 0.34f}, {"offset", {0.0f, 3.65f, 0.0f}}, {"color", accent_a}}}}}
                });
            }
            else if ((want_car || cyber) && hasModel("models/bugadi.glb"))
            {
                entities.push_back(Json{
                    {"name", "Hero_Hypercar"},
                    {"transform", {{"position", {0.0f, 0.24f, 0.1f}}, {"euler", {0.0f, 24.0f, 0.0f}}}},
                    {"mesh", {{"model", "models/bugadi.glb"}, {"auto_normalize_size", 3.5f}, {"ground_align", true}}},
                    {"components", {{"text", {{"text", title}, {"size", 0.32f}, {"offset", {0.0f, 1.85f, 0.0f}}, {"color", accent_a}}}}}
                });
                if (hasModel("models/gtr.glb") && containsAny(pl, prompt, {"two", "gtr", "race", "双车", "两辆", "赛车"}))
                {
                    entities.push_back(Json{
                        {"name", "Companion_GTR"},
                        {"transform", {{"position", {3.8f, 0.0f, -1.6f}}, {"euler", {0.0f, -28.0f, 0.0f}}}},
                        {"mesh", {{"model", "models/gtr.glb"}, {"auto_normalize_size", 3.1f}, {"ground_align", true}}}
                    });
                }
            }
            else if (want_human && hasModel("models/genesis_humanoid.glb"))
            {
                entities.push_back(Json{
                    {"name", "Hero_Guardian"},
                    {"transform", {{"position", {0.0f, 0.24f, 0.0f}}}},
                    {"mesh", {{"model", "models/genesis_humanoid.glb"}, {"auto_normalize_size", 2.6f}, {"ground_align", true}}}
                });
            }
            else if (hasModel("models/webgpu_validation.glb"))
            {
                entities.push_back(Json{
                    {"name", "Hero_Sculpture"},
                    {"transform", {{"position", {0.0f, 0.24f, 0.0f}}}},
                    {"mesh", {{"model", "models/webgpu_validation.glb"}, {"auto_normalize_size", 2.2f}, {"ground_align", true}}}
                });
            }

            // Surrounding colonnade / neon pylons + PBR spheres
            const int pillar_count = 6;
            const float radius = 5.6f;
            const char *sphere_mats[4] = {"AI_Gold", "AI_Chrome", "AI_JadeSSS", "AI_Velvet"};
            for (int i = 0; i < pillar_count; ++i)
            {
                const float angle = (float)i * (6.2831853f / (float)pillar_count) + 0.52f;
                const float px = std::cos(angle) * radius;
                const float pz = std::sin(angle) * radius;
                entities.push_back(Json{
                    {"name", "ArchPillar_" + std::to_string(i)},
                    {"transform", {{"position", {px, 1.6f, pz}}, {"scale", {0.42f, 3.2f, 0.42f}}}},
                    {"mesh", {{"kind", "box"}, {"size", 1.0f}}},
                    {"material", (i % 2 == 0) ? "AI_Pedestal" : "AI_Chrome"}
                });
                entities.push_back(Json{
                    {"name", "PylonBeacon_" + std::to_string(i)},
                    {"transform", {{"position", {px, 3.38f, pz}}}},
                    {"mesh", {{"kind", "sphere"}, {"size", 0.36f}, {"detail", 32}}},
                    {"material", (i % 2 == 0) ? "AI_NeonA" : "AI_NeonB"}
                });
            }

            for (int i = 0; i < 4; ++i)
            {
                const float sx = -3.0f + (float)i * 2.0f;
                const float sy = physics_lab ? (3.2f + (float)i * 0.9f) : 0.65f;
                const float sz = 2.85f;
                Json orb = {
                    {"name", std::string("PBR_Orb_") + std::to_string(i)},
                    {"transform", {{"position", {sx, sy, sz}}}},
                    {"mesh", {{"kind", "sphere"}, {"size", 0.72f}, {"detail", 48}}},
                    {"material", sphere_mats[i % 4]}
                };
                if (physics_lab)
                {
                    orb["components"] = Json{
                        {"rigidbody", {{"type", "dynamic"}, {"mass", 1.2f}, {"restitution", 0.78f}}},
                        {"collider", {{"shape", "sphere"}, {"radius", 0.36f}}}
                    };
                }
                entities.push_back(std::move(orb));
            }

            // Atmospheric 3D particle emitter(s)
            if (particle_preset == "Snow")
            {
                entities.push_back(Json{
                    {"name", "Atmosphere_Particles"},
                    {"transform", {{"position", {0.0f, 7.2f, 0.0f}}}},
                    {"components", {{"particle_emitter", {
                        {"preset", "Snow"}, {"capacity", 1800}, {"emission_rate", 200.0f},
                        {"shape", "box"}, {"shape_extents", {8.5f, 0.6f, 8.5f}},
                        {"base_size", 0.11f}, {"prewarm", 2.5f}
                    }}}}
                });
            }
            else if (particle_preset == "Fire")
            {
                entities.push_back(Json{
                    {"name", "Sanctuary_Bonfire"},
                    {"transform", {{"position", {0.0f, 0.28f, 2.2f}}}},
                    {"components", {
                        {"particle_emitter", {{"preset", "Fire"}, {"capacity", 1500}, {"emission_rate", 180.0f}, {"additive", true}, {"base_size", 0.22f}, {"prewarm", 1.8f}}},
                        {"light", {{"type", "point"}, {"intensity", 26.0f}, {"range", 14.0f}, {"color", {1.0f, 0.55f, 0.16f, 1.0f}}}}
                    }}
                });
            }
            else
            {
                entities.push_back(Json{
                    {"name", "Stage_Particles_L"},
                    {"transform", {{"position", {-2.8f, 0.35f, -1.6f}}}},
                    {"components", {{"particle_emitter", {
                        {"preset", particle_preset}, {"capacity", 1100}, {"emission_rate", 120.0f},
                        {"additive", true}, {"base_size", 0.14f}, {"prewarm", 1.6f},
                        {"start_color", accent_a}
                    }}}}
                });
                entities.push_back(Json{
                    {"name", "Stage_Particles_R"},
                    {"transform", {{"position", {2.8f, 0.35f, -1.6f}}}},
                    {"components", {{"particle_emitter", {
                        {"preset", particle_preset}, {"capacity", 1100}, {"emission_rate", 120.0f},
                        {"additive", true}, {"base_size", 0.14f}, {"prewarm", 1.6f},
                        {"start_color", accent_b}
                    }}}}
                });
            }

            doc["entities"] = std::move(entities);
            return doc.dump(2);
        }

        SceneGenerationResult AiSceneGenerator::generate(const SceneGenerationRequest &req)
        {
            if (busy_.load())
            {
                // A background job owns `worker_client_`; use an isolated client copy
                // so synchronous callers remain 100% thread-safe.
                LlmClient isolated_client(client_.config());
                return generateWithClient(isolated_client, req);
            }
            return generateWithClient(client_, req);
        }

        SceneGenerationResult AiSceneGenerator::generateWithClient(LlmClient &client,
                                                                   const SceneGenerationRequest &req,
                                                                   std::function<void(const std::string &)> status_cb)
        {
            const auto t0 = std::chrono::steady_clock::now();
            SceneGenerationResult out;

            if (req.prompt.empty())
            {
                out.error = "Prompt is empty";
                return out;
            }

            std::string ext_model_rel;
            std::string ext_note;
            if (req.generate_external_hero)
            {
                if (!External3DProvider::isConfigured())
                {
                    ext_note = "External 3D provider skipped (configure ~/.config/genesis-render/providers.local.json).";
                    GEN_LOG_WARN("[AI] %s", ext_note.c_str());
                }
                else
                {
                    std::string slug_scene = makeSafeSlug(req.prompt);
                    std::string stem = slug_scene;
                    const size_t dot = stem.find(".scene.json");
                    if (dot != std::string::npos) stem = stem.substr(0, dot);
                    const std::string glb_rel = "models/ai_generated/" + stem + ".glb";
                    const std::string glb_abs = ResourceIO::joinPath(req.asset_root, glb_rel);

                    External3DProvider ext_prov;
                    External3DRequest ereq;
                    ereq.prompt = req.prompt;
                    ereq.out_glb_path = glb_abs;
                    ereq.capability = req.external_3d_capability;
                    ereq.face_limit = req.external_3d_face_limit > 0 ? req.external_3d_face_limit : 40000;
                    ereq.max_credits = req.external_3d_max_credits > 0 ? req.external_3d_max_credits : 100;

                    if (status_cb) status_cb("Contacting configured external 3D asset provider...");
                    External3DResult eres = ext_prov.generate3DModel(
                        ereq,
                        [&](int /*pct*/, const std::string &stage)
                        {
                            if (status_cb) status_cb(stage);
                        });
                    if (eres.ok)
                    {
                        ext_model_rel = glb_rel;
                        out.generated_glb_rel = glb_rel;
                        out.external_3d_credits = eres.credits_quoted;
                        out.external_3d_triangles = eres.triangles;
                        ext_note = "External 3D provider generated 2K PBR GLB -> `" + glb_rel + "` (" +
                                   std::to_string(eres.triangles) + " tris)";
                    }
                    else
                    {
                        ext_note = "External 3D fallback (" + eres.error + ")";
                        GEN_LOG_WARN("[AI] %s", ext_note.c_str());
                    }
                }
            }

            std::string raw_json_candidate;
            std::string llm_summary;

            if (req.mode != GenerationBackendMode::LocalSynthesizer)
            {
                if (status_cb) status_cb("Authoring .scene.json via remote LLM gateway...");
                client.autoDiscover();
                if (LlmClient::httpSupported() && (client.hasCredentials() ||
                    client.config().base_url.find("127.0.0.1") != std::string::npos ||
                    client.config().base_url.find("localhost") != std::string::npos))
                {
                    std::vector<LlmMessage> msgs;
                    msgs.push_back(LlmMessage{"system", buildSystemPrompt(req.asset_root)});
                    const size_t history_keep = std::min<size_t>(req.chat_history.size(), 6);
                    for (size_t i = req.chat_history.size() - history_keep; i < req.chat_history.size(); ++i)
                        msgs.push_back(req.chat_history[i]);

                    std::string user_msg = "User Scene Request:\n" + req.prompt;
                    if (!ext_model_rel.empty())
                    {
                        user_msg += "\n\nMANDATORY HERO 3D ASSET: A bespoke 2K PBR GLB was just generated at \"" +
                                    ext_model_rel +
                                    "\". Mount it as the main centerpiece entity with auto_normalize_size: 3.2 and ground_align: true.";
                    }
                    if (!req.existing_scene_json.empty())
                    {
                        user_msg += "\n\nCurrent Active Scene Asset JSON (modify/extend this scene as requested and return the complete updated JSON):\n";
                        user_msg += req.existing_scene_json;
                    }
                    msgs.push_back(LlmMessage{"user", user_msg});

                    LlmResponse resp = client.complete(msgs);
                    if (resp.ok)
                    {
                        std::string clean_tmp, err_tmp;
                        if (extractAndSanitizeSceneJson(resp.text, req.asset_root, clean_tmp, out.scene_name,
                                                        out.entity_count, out.material_count,
                                                        &err_tmp, &llm_summary))
                        {
                            raw_json_candidate = std::move(clean_tmp);
                            out.used_remote_llm = true;
                            out.model_used = resp.resolved_model + " (Remote/" + resp.wire_used + ")";
                        }
                        else if (req.mode == GenerationBackendMode::RemoteStrict)
                        {
                            out.error = "Remote LLM returned invalid scene JSON: " + err_tmp;
                            return out;
                        }
                        else
                        {
                            GEN_LOG_WARN("[AI] Remote LLM output sanitization failed (%s), falling back to semantic synthesizer",
                                         err_tmp.c_str());
                        }
                    }
                    else if (req.mode == GenerationBackendMode::RemoteStrict)
                    {
                        out.error = "Remote LLM request failed: " + resp.error;
                        return out;
                    }
                    else
                    {
                        GEN_LOG_WARN("[AI] Remote LLM unavailable (%s); using built-in Semantic Scene Synthesizer",
                                     resp.error.c_str());
                    }
                }
                else if (req.mode == GenerationBackendMode::RemoteStrict)
                {
                    out.error = "No remote LLM credentials found (check env, ~/.config/genesis-render/providers.local.json, or ~/.codex/auth.json)";
                    return out;
                }
            }

            if (raw_json_candidate.empty())
            {
                if (status_cb) status_cb("Composing 3D scene asset...");
                const std::string synth = synthesizeSemanticSceneJson(
                    req.prompt, req.asset_root, req.existing_scene_json, ext_model_rel);
                std::string err_tmp;
                if (!extractAndSanitizeSceneJson(synth, req.asset_root, raw_json_candidate, out.scene_name,
                                                 out.entity_count, out.material_count,
                                                 &err_tmp, &llm_summary))
                {
                    out.error = "Semantic synthesizer error: " + err_tmp;
                    return out;
                }
                out.used_remote_llm = false;
                out.model_used = "genesis-semantic-synthesizer-v2 (Offline Fallback)";
            }

            // Guarantee freshly generated external 3D GLB is mounted even if the LLM omitted it
            if (!ext_model_rel.empty() && raw_json_candidate.find(ext_model_rel) == std::string::npos)
            {
                try
                {
                    Json doc = Json::parse(raw_json_candidate);
                    if (doc.contains("entities") && doc["entities"].is_array())
                    {
                        doc["entities"].push_back(Json{
                            {"name", "Hero_External3D"},
                            {"transform", {{"position", {0.0f, 0.24f, 0.0f}}, {"euler", {0.0f, 18.0f, 0.0f}}}},
                            {"mesh", {{"model", ext_model_rel}, {"auto_normalize_size", 3.2f}, {"ground_align", true}}}
                        });
                        out.entity_count = doc["entities"].size();
                        raw_json_candidate = doc.dump(2);
                    }
                }
                catch (...)
                {
                }
            }
            if (!ext_model_rel.empty())
                out.model_used += " + External3D";

            // Persist `.scene.json` asset to disk
            std::error_code ec;
            std::filesystem::create_directories(req.output_dir, ec);
            std::string filename = req.preferred_filename.empty()
                                       ? makeSafeSlug(out.scene_name.empty() ? req.prompt : out.scene_name)
                                       : req.preferred_filename;
            if (filename.find(".json") == std::string::npos)
                filename += ".scene.json";
            const std::string full_path = ResourceIO::joinPath(req.output_dir, filename);
            const size_t tid_hash = std::hash<std::thread::id>{}(std::this_thread::get_id());
            const std::string tmp_path = full_path + ".tmp." + std::to_string(tid_hash);

            {
                std::ofstream fp(tmp_path, std::ios::binary | std::ios::trunc);
                if (!fp.is_open())
                {
                    out.error = "Cannot write generated scene asset to: " + full_path;
                    return out;
                }
                fp.write(raw_json_candidate.data(), (std::streamsize)raw_json_candidate.size());
                fp.flush();
                fp.close();
            }
            std::filesystem::rename(tmp_path, full_path, ec);
            if (ec)
            {
                std::filesystem::copy_file(tmp_path, full_path,
                                           std::filesystem::copy_options::overwrite_existing, ec);
                std::filesystem::remove(tmp_path, ec);
            }

            out.ok = true;
            out.scene_json = std::move(raw_json_candidate);
            out.saved_path = full_path;
            if (!llm_summary.empty())
            {
                out.summary = llm_summary;
            }
            else
            {
                out.summary = "已生成完整场景资产 `" + filename + "`（共 " +
                              std::to_string(out.entity_count) + " 个实体、" +
                              std::to_string(out.material_count) + " 种材质），已自动加载至视口渲染。";
            }
            if (!ext_note.empty())
                out.summary += "\n" + ext_note;

            const auto t1 = std::chrono::steady_clock::now();
            out.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
            GEN_LOG_INFO("[AI] Generated scene '%s' -> %s (%zu entities, %zu materials, %.1f ms, model=%s)",
                         out.scene_name.c_str(), out.saved_path.c_str(), out.entity_count,
                         out.material_count, out.elapsed_ms, out.model_used.c_str());
            return out;
        }

        bool AiSceneGenerator::startAsync(const SceneGenerationRequest &req)
        {
            if (busy_.load()) return false;
            if (worker_.joinable()) worker_.join();
            // Snapshot UI-thread config into dedicated worker_client_ while no worker is active:
            // eliminates all cross-thread string races while keeping worker_client_'s TLS pool warm!
            client_.autoDiscover();
            worker_client_.config() = client_.config();
            has_result_.store(false);
            busy_.store(true);
            setProgressMessage(req.generate_external_hero
                                   ? "Starting External 3D + Scene Studio generation..."
                                   : "Requesting remote LLM & authoring .scene.json asset...");
            worker_ = std::thread([this, req]()
            {
                SceneGenerationResult r = generateWithClient(
                    worker_client_,
                    req,
                    [this](const std::string &stage) { setProgressMessage(stage); });
                {
                    std::lock_guard<std::mutex> lock(result_mutex_);
                    pending_result_ = std::move(r);
                    progress_message_.clear();
                }
                has_result_.store(true);
                busy_.store(false);
            });
            return true;
        }

        bool AiSceneGenerator::pollCompleted(SceneGenerationResult &out)
        {
            if (!has_result_.load()) return false;
            if (worker_.joinable()) worker_.join();
            // Worker has exited; safely propagate any discovered gateway URL/model back to UI client
            client_.config().base_url = worker_client_.config().base_url;
            client_.config().model = worker_client_.config().model;
            {
                std::lock_guard<std::mutex> lock(result_mutex_);
                out = std::move(pending_result_);
            }
            has_result_.store(false);
            return true;
        }
    } // namespace AI
} // namespace Genesis
