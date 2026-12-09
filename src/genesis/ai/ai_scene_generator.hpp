/*
 * Genesis Render - AI Native Conversational Scene Asset Generator
 *
 * Bridges natural-language chat descriptions to full `.scene.json` scene
 * assets via TTADK LLMBox (`gpt-6.1-sol` / `*6.1*sol*`), with asynchronous
 * background worker execution, schema validation/sanitization, multi-turn
 * incremental scene refinement, and a deterministic offline semantic scene
 * synthesizer fallback.
 */
#ifndef __GENESIS_AI_SCENE_GENERATOR_HPP__
#define __GENESIS_AI_SCENE_GENERATOR_HPP__

#include "ai/llm_client.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Genesis
{
    namespace AI
    {
        enum class GenerationBackendMode : uint32_t
        {
            Auto = 0,        // Prefer TTADK LLMBox (6.1 sol); fallback to Semantic Synthesizer if offline
            LlmBoxStrict,    // Require live TTADK LLMBox HTTP completion
            LocalSynthesizer // Deterministic local natural-language semantic synthesizer
        };

        struct SceneGenerationRequest
        {
            std::string prompt;
            std::string asset_root = "assets";
            std::string output_dir = "assets/scenes/ai_generated";
            std::string preferred_filename;          // Optional slug; auto-generated from prompt if empty
            std::string existing_scene_json;         // Non-empty when refining the currently loaded scene
            std::vector<LlmMessage> chat_history;    // Prior conversation turns
            GenerationBackendMode mode = GenerationBackendMode::Auto;
        };

        struct SceneGenerationResult
        {
            bool ok = false;
            bool used_llmbox = false;
            std::string summary;             // Assistant reply shown in the Chat UI
            std::string scene_name;          // Title extracted from the generated asset
            std::string scene_json;          // Validated `.scene.json` text
            std::string saved_path;          // Full path written on disk
            std::string model_used;          // e.g. "gpt-6.1-sol (TTADK LLMBox)" or "genesis-semantic-v2"
            double elapsed_ms = 0.0;
            size_t entity_count = 0;
            size_t material_count = 0;
            std::string error;
        };

        class AiSceneGenerator
        {
        public:
            AiSceneGenerator();
            ~AiSceneGenerator();

            AiSceneGenerator(const AiSceneGenerator &) = delete;
            AiSceneGenerator &operator=(const AiSceneGenerator &) = delete;

            LlmClient &client() { return client_; }
            const LlmClient &client() const { return client_; }

            // Synchronous generation (safe for CLI / tests / worker threads).
            SceneGenerationResult generate(const SceneGenerationRequest &req);

            // Asynchronous generation for interactive UI: runs on a background
            // thread so 60 FPS rendering stays completely smooth.
            bool startAsync(const SceneGenerationRequest &req);
            bool isBusy() const { return busy_.load(); }
            bool pollCompleted(SceneGenerationResult &out);
            void waitIdle();

            // Builds the system prompt describing Genesis Scene Asset v2 schema
            // and the real models/textures discovered under `asset_root`.
            static std::string buildSystemPrompt(const std::string &asset_root);

            // Extracts a JSON object from raw LLM output (stripping markdown
            // fences/prose), repairs missing camera/lights/render defaults, and
            // verifies referenced model paths against `asset_root`.
            static bool extractAndSanitizeSceneJson(const std::string &raw_text,
                                                    const std::string &asset_root,
                                                    std::string &clean_json_out,
                                                    std::string &scene_name_out,
                                                    size_t &entities_out,
                                                    size_t &materials_out,
                                                    std::string *error_out = nullptr,
                                                    std::string *summary_out = nullptr);

            // Deterministic natural-language -> `.scene.json` semantic composer
            // supporting Chinese & English descriptions (themes, vehicles/mechs/
            // characters, PBR materials, lights, particles, physics, Lua motion).
            static std::string synthesizeSemanticSceneJson(const std::string &prompt,
                                                           const std::string &asset_root,
                                                           const std::string &existing_scene_json = "");

        private:
            static SceneGenerationResult generateWithClient(LlmClient &client,
                                                            const SceneGenerationRequest &req);

            LlmClient client_;
            LlmClient worker_client_; // Dedicated background-thread client (zero data race + persistent TLS pool)
            std::thread worker_;
            std::atomic<bool> busy_{false};
            std::atomic<bool> has_result_{false};
            mutable std::mutex result_mutex_;
            SceneGenerationResult pending_result_;
        };
    } // namespace AI
} // namespace Genesis

#endif /* __GENESIS_AI_SCENE_GENERATOR_HPP__ */
