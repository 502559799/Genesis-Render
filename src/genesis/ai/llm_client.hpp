/*
 * Genesis Render - OpenAI-Compatible & Responses-API LLM HTTP client
 *
 * Connects to any OpenAI-compatible or Responses-API LLM gateway using
 * environment variables (`GENESIS_LLM_BASE_URL`, `GENESIS_LLM_API_KEY`,
 * `GENESIS_LLM_MODEL`), optional local provider config
 * (`~/.config/genesis-render/providers.local.json`), or standard
 * `~/.codex/config.toml` + `~/.codex/auth.json`, supporting both
 * `/v1/chat/completions` and `/v1/responses` wire protocols with SSE streaming.
 */
#ifndef __GENESIS_AI_LLM_CLIENT_HPP__
#define __GENESIS_AI_LLM_CLIENT_HPP__

#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace Genesis
{
    namespace AI
    {
        enum class WireProtocol : uint32_t
        {
            Auto = 0,          // Try /v1/chat/completions, auto-fallback to /v1/responses
            ChatCompletions,   // POST /v1/chat/completions
            Responses          // POST /v1/responses (Responses / Codex wire_api)
        };

        struct LlmConfig
        {
            std::string base_url = "https://api.openai.com/v1";
            std::string api_key;                  // Bearer token (auto-discovered if empty)
            std::string auth_source = "none";     // Diagnostic label (e.g. "env:OPENAI_API_KEY")
            std::string model = "gpt-4.1";        // Preferred model ID
            WireProtocol protocol = WireProtocol::Auto;
            float temperature = 0.25f;
            uint32_t max_tokens = 8192;
            uint32_t timeout_seconds = 75;
            bool allow_local_config = true;
            bool allow_fallback_domains = true;
            bool prefer_stream_responses = false;
            std::string secondary_bearer_token;   // Optional alternate token
            std::vector<std::pair<std::string, std::string>> extra_headers;
        };

        struct LlmMessage
        {
            std::string role;    // "system" | "user" | "assistant"
            std::string content;
        };

        struct LlmResponse
        {
            bool ok = false;
            int http_status = 0;
            std::string text;
            std::string resolved_model;
            std::string resolved_url;
            std::string wire_used;
            double elapsed_ms = 0.0;
            std::string error;
        };

        class LlmClient
        {
        public:
            LlmClient();
            explicit LlmClient(const LlmConfig &cfg);
            ~LlmClient();

            LlmClient(const LlmClient &other);
            LlmClient &operator=(const LlmClient &other);

            LlmConfig &config() { return cfg_; }
            const LlmConfig &config() const { return cfg_; }

            // Populates `cfg_.base_url` and `cfg_.api_key` from environment
            // variables, `~/.config/genesis-render/providers.local.json`,
            // and `~/.codex/config.toml` + `~/.codex/auth.json`.
            void autoDiscover(bool force = false);

            bool hasCredentials() const { return !cfg_.api_key.empty(); }
            static bool httpSupported();

            // Queries GET <base_url>/v1/models and returns all model IDs.
            bool listModels(std::vector<std::string> &models_out,
                            std::string *preferred_model_out = nullptr,
                            std::string *error_out = nullptr);

            // Synchronous completion call (intended to be invoked on a worker
            // thread by AiSceneGenerator so the render loop never blocks).
            LlmResponse complete(const std::vector<LlmMessage> &messages);

            static std::string normalizeModelId(const std::string &model);
            static std::string selectBestModel(const std::vector<std::string> &models,
                                               const std::string &fallback = "gpt-4.1");

        private:
            struct RawHttpResult
            {
                bool transport_ok = false;
                int status_code = 0;
                std::string body;
                std::string error;
            };

            RawHttpResult performHttp(const std::string &method, const std::string &url,
                                      const std::string &bearer_token, const std::string &json_body,
                                      uint32_t timeout_sec) const;

            LlmResponse completeAgainstGateway(const std::string &base_url,
                                               const std::string &model_id,
                                               const std::vector<LlmMessage> &messages);

            LlmConfig cfg_;
            bool discovered_ = false;
            mutable std::mutex curl_mutex_;
            mutable void *curl_handle_ = nullptr; // Persistent CURL* for TCP/TLS connection reuse
        };
    } // namespace AI
} // namespace Genesis

#endif /* __GENESIS_AI_LLM_CLIENT_HPP__ */
