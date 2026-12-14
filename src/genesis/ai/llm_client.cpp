/*
 * Genesis Render - OpenAI-Compatible & Responses-API LLM HTTP client implementation
 */
#include "ai/llm_client.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "resource/resource_types.hpp"

#include "external/json.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <sstream>
#include <string_view>
#include <thread>

#if defined(GENESIS_ENABLE_CURL) && GENESIS_ENABLE_CURL
#include <curl/curl.h>
#endif

namespace Genesis
{
    namespace AI
    {
        using Json = nlohmann::json;

        namespace
        {
            std::string toLowerCopy(std::string s)
            {
                for (char &c : s) c = (char)std::tolower((unsigned char)c);
                return s;
            }

            std::string trimWhitespace(std::string s)
            {
                while (!s.empty() && std::isspace((unsigned char)s.front())) s.erase(s.begin());
                while (!s.empty() && std::isspace((unsigned char)s.back())) s.pop_back();
                return s;
            }

            std::string trimTrailingSlash(std::string u)
            {
                u = trimWhitespace(std::move(u));
                while (!u.empty() && u.back() == '/') u.pop_back();
                return u;
            }

            bool endsWithV1(const std::string &base)
            {
                return base.size() >= 3 && base.compare(base.size() - 3, 3, "/v1") == 0;
            }

            std::string envFirstNonEmpty(std::initializer_list<const char *> names, const char **matched = nullptr)
            {
                for (const char *n : names)
                {
                    const char *v = std::getenv(n);
                    if (v && v[0] != '\0')
                    {
                        if (matched) *matched = n;
                        return std::string(v);
                    }
                }
                return {};
            }

            std::string unquoteTomlString(std::string v)
            {
                v = trimWhitespace(std::move(v));
                if (v.size() >= 2 && ((v.front() == '"' && v.back() == '"') || (v.front() == '\'' && v.back() == '\'')))
                    return v.substr(1, v.size() - 2);
                return v;
            }

            // Reads OpenAI/Codex access token from `~/.codex/auth.json`.
            std::string readCodexAccessToken(std::string &source_out)
            {
                const char *home = std::getenv("HOME");
                if (!home || home[0] == '\0') return {};

                const std::string path = std::string(home) + "/.codex/auth.json";
                std::string text;
                if (!ResourceIO::readFileText(path, text) || text.empty()) return {};

                try
                {
                    Json doc = Json::parse(text);
                    if (doc.contains("OPENAI_API_KEY") && doc["OPENAI_API_KEY"].is_string())
                    {
                        std::string k = doc["OPENAI_API_KEY"].get<std::string>();
                        if (!k.empty())
                        {
                            source_out = "~/.codex/auth.json:OPENAI_API_KEY";
                            return k;
                        }
                    }
                    if (doc.contains("tokens") && doc["tokens"].is_object() &&
                        doc["tokens"].contains("access_token") && doc["tokens"]["access_token"].is_string())
                    {
                        std::string k = doc["tokens"]["access_token"].get<std::string>();
                        if (!k.empty())
                        {
                            source_out = "~/.codex/auth.json:tokens.access_token";
                            return k;
                        }
                    }
                }
                catch (...)
                {
                }
                return {};
            }

            struct LocalProviderDiscovery
            {
                bool found = false;
                std::string base_url;
                std::string wire_api;
                std::string default_model;
                std::string api_key;
                std::string auth_source;
                bool requires_openai_auth = false;
                std::vector<std::pair<std::string, std::string>> headers;
            };

            // Optional user-local LLM profile in `~/.config/genesis-render/providers.local.json`.
            LocalProviderDiscovery discoverLocalProvidersJson()
            {
                LocalProviderDiscovery out;
                const char *home = std::getenv("HOME");
                if (!home || home[0] == '\0') return out;
                const char *ov = std::getenv("GENESIS_PROVIDERS_CONFIG");
                const std::string path = (ov && ov[0] != '\0')
                                             ? std::string(ov)
                                             : (std::string(home) + "/.config/genesis-render/providers.local.json");
                std::string text;
                if (!ResourceIO::readFileText(path, text) || text.empty()) return out;
                try
                {
                    Json doc = Json::parse(text);
                    if (doc.contains("llm") && doc["llm"].is_object())
                    {
                        const Json &l = doc["llm"];
                        out.base_url = trimTrailingSlash(l.value("base_url", ""));
                        out.wire_api = toLowerCopy(l.value("wire_api", ""));
                        out.default_model = trimWhitespace(l.value("model", ""));
                        out.api_key = trimWhitespace(l.value("api_key", ""));
                        if (!out.api_key.empty()) out.auth_source = "providers.local.json:llm.api_key";
                        if (l.contains("extra_headers") && l["extra_headers"].is_object())
                        {
                            for (auto it = l["extra_headers"].begin(); it != l["extra_headers"].end(); ++it)
                                if (it.value().is_string())
                                    out.headers.emplace_back(it.key(), it.value().get<std::string>());
                        }
                        out.found = (!out.base_url.empty() || !out.api_key.empty() || !out.default_model.empty());
                    }
                }
                catch (...)
                {
                }
                return out;
            }

            // Generically parses `~/.codex/config.toml` for the user's active
            // `model_provider` section `[model_providers.<name>]` and `.http_headers`.
            LocalProviderDiscovery discoverCodexProviderToml()
            {
                LocalProviderDiscovery out;
                const char *home = std::getenv("HOME");
                if (!home || home[0] == '\0') return out;

                const std::string path = std::string(home) + "/.codex/config.toml";
                std::string text;
                if (!ResourceIO::readFileText(path, text) || text.empty()) return out;

                // First pass: find top-level `model_provider` and `model`
                std::string configured_provider;
                {
                    std::istringstream p1(text);
                    std::string line;
                    while (std::getline(p1, line))
                    {
                        const size_t hash_pos = line.find('#');
                        if (hash_pos != std::string::npos && line.find('"') == std::string::npos)
                            line = line.substr(0, hash_pos);
                        line = trimWhitespace(line);
                        if (line.empty()) continue;
                        if (line.front() == '[') break;
                        const size_t eq = line.find('=');
                        if (eq == std::string::npos) continue;
                        const std::string k = trimWhitespace(line.substr(0, eq));
                        const std::string v = unquoteTomlString(line.substr(eq + 1));
                        if (k == "model_provider" && !v.empty()) configured_provider = v;
                        else if (k == "model" && !v.empty()) out.default_model = v;
                    }
                }

                std::istringstream iss(text);
                std::string line;
                std::string current_section;
                std::string active_provider_prefix;
                const std::string target_section =
                    configured_provider.empty() ? std::string() : ("model_providers." + toLowerCopy(configured_provider));

                while (std::getline(iss, line))
                {
                    const size_t hash_pos = line.find('#');
                    if (hash_pos != std::string::npos && line.find('"') == std::string::npos)
                        line = line.substr(0, hash_pos);
                    line = trimWhitespace(line);
                    if (line.empty()) continue;

                    if (line.front() == '[' && line.back() == ']')
                    {
                        current_section = trimWhitespace(line.substr(1, line.size() - 2));
                        const std::string low_sec = toLowerCopy(current_section);
                        if (!target_section.empty())
                        {
                            if (low_sec == target_section)
                            {
                                active_provider_prefix = current_section;
                                out.found = true;
                            }
                        }
                        else if (active_provider_prefix.empty() &&
                                 low_sec.rfind("model_providers.", 0) == 0 &&
                                 low_sec.find(".http_headers") == std::string::npos)
                        {
                            active_provider_prefix = current_section;
                            out.found = true;
                        }
                        continue;
                    }

                    if (current_section.empty() || active_provider_prefix.empty()) continue;

                    const size_t eq = line.find('=');
                    if (eq == std::string::npos) continue;
                    const std::string key = trimWhitespace(line.substr(0, eq));
                    const std::string val = unquoteTomlString(line.substr(eq + 1));

                    if (current_section == active_provider_prefix)
                    {
                        if (key == "base_url" && !val.empty()) out.base_url = trimTrailingSlash(val);
                        else if (key == "wire_api" && !val.empty()) out.wire_api = toLowerCopy(val);
                        else if (key == "requires_openai_auth") out.requires_openai_auth = (val == "true");
                    }
                    else if (current_section == active_provider_prefix + ".http_headers")
                    {
                        if (!key.empty() && !val.empty())
                            out.headers.emplace_back(key, val);
                    }
                }
                return out;
            }

#if defined(GENESIS_ENABLE_CURL) && GENESIS_ENABLE_CURL
            void ensureCurlInit()
            {
                static std::once_flag once;
                std::call_once(once, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });
            }

            bool cancellationRequested(const LlmConfig &cfg) noexcept
            {
                try { return cfg.should_cancel && cfg.should_cancel(); }
                catch (...) { return true; } // Never unwind through libcurl.
            }

            TransportFailure transportFailure(CURLcode code, bool unsent)
            {
                switch (code)
                {
                case CURLE_URL_MALFORMAT:
                case CURLE_UNSUPPORTED_PROTOCOL: return TransportFailure::InvalidUrl;
                case CURLE_COULDNT_RESOLVE_HOST: return TransportFailure::Dns;
                case CURLE_COULDNT_RESOLVE_PROXY: return TransportFailure::ProxyDns;
                case CURLE_COULDNT_CONNECT: return TransportFailure::Connect;
                case CURLE_OPERATION_TIMEDOUT:
                    return unsent ? TransportFailure::ConnectTimeout : TransportFailure::ResponseTimeout;
                case CURLE_SSL_CONNECT_ERROR:
                case CURLE_SSL_CERTPROBLEM:
                case CURLE_SSL_CACERT_BADFILE:
                case CURLE_PEER_FAILED_VERIFICATION: return TransportFailure::Tls;
                case CURLE_GOT_NOTHING:
                case CURLE_PARTIAL_FILE:
                case CURLE_SEND_ERROR:
                case CURLE_RECV_ERROR: return TransportFailure::Disconnected;
                case CURLE_ABORTED_BY_CALLBACK: return TransportFailure::Cancelled;
                default: return TransportFailure::Other;
                }
            }
#endif

            std::string extractChatCompletionText(const Json &doc)
            {
                if (!doc.contains("choices") || !doc["choices"].is_array() || doc["choices"].empty())
                    return {};
                const Json &c0 = doc["choices"][0];
                if (c0.contains("message") && c0["message"].is_object())
                {
                    const Json &msg = c0["message"];
                    if (msg.contains("content"))
                    {
                        if (msg["content"].is_string()) return msg["content"].get<std::string>();
                        if (msg["content"].is_array())
                        {
                            std::string joined;
                            for (const Json &part : msg["content"])
                            {
                                if (part.is_string()) joined += part.get<std::string>();
                                else if (part.is_object() && part.contains("text") && part["text"].is_string())
                                    joined += part["text"].get<std::string>();
                            }
                            return joined;
                        }
                    }
                }
                if (c0.contains("text") && c0["text"].is_string())
                    return c0["text"].get<std::string>();
                return {};
            }

            std::string extractResponsesApiText(const Json &doc)
            {
                if (doc.contains("output_text") && doc["output_text"].is_string())
                {
                    std::string direct = doc["output_text"].get<std::string>();
                    if (!direct.empty()) return direct;
                }
                if (doc.contains("output") && doc["output"].is_array())
                {
                    std::string acc;
                    for (const Json &item : doc["output"])
                    {
                        if (!item.is_object()) continue;
                        if (item.contains("text") && item["text"].is_string())
                            acc += item["text"].get<std::string>();
                        if (item.contains("content") && item["content"].is_array())
                        {
                            for (const Json &part : item["content"])
                            {
                                if (!part.is_object()) continue;
                                const std::string ptype = part.contains("type") && part["type"].is_string()
                                                              ? part["type"].get<std::string>()
                                                              : "";
                                if (ptype == "reasoning") continue;
                                if (part.contains("text") && part["text"].is_string())
                                    acc += part["text"].get<std::string>();
                            }
                        }
                    }
                    if (!acc.empty()) return acc;
                }
                return extractChatCompletionText(doc);
            }

#if defined(GENESIS_ENABLE_CURL) && GENESIS_ENABLE_CURL
            // One receiver per HTTP attempt. libcurl boundaries need not coincide
            // with SSE records, lines, or even UTF-8 code points.
            struct TransferProgress
            {
                using Clock = std::chrono::steady_clock;
                const LlmConfig &config;
                CURL *curl;
                std::string &body; // Raw JSON, or just the assembled assistant text for SSE
                LlmProgress info;
                Clock::time_point start = Clock::now(), last_text = start;
                bool transferred = false, classified = false, stream = false, terminal = false;
                TransportFailure failure = TransportFailure::None;
                std::string line, event, data;

                void notify() const noexcept
                {
                    try { if (config.on_progress) config.on_progress(info); }
                    catch (...) {} // UI callbacks must not unwind through libcurl.
                }

                bool stop() noexcept
                {
                    if (cancellationRequested(config)) failure = TransportFailure::Cancelled;
                    if (failure != TransportFailure::None) return true;
                    if (info.model.empty() || terminal) return false;
                    const auto now = Clock::now();
                    if (info.first_text_ms < 0 && config.first_text_timeout_seconds &&
                        now - start >= std::chrono::seconds(config.first_text_timeout_seconds))
                        failure = TransportFailure::FirstTextTimeout;
                    if (info.first_text_ms >= 0 && config.idle_timeout_seconds &&
                        now - last_text >= std::chrono::seconds(config.idle_timeout_seconds))
                        failure = TransportFailure::IdleTimeout;
                    return failure != TransportFailure::None;
                }

                void text(const std::string &value, bool replace = false)
                {
                    if (value.empty()) return;
                    if (replace)
                    {
                        body.clear();
                        info.characters = 0;
                    }
                    body += value;
                    last_text = Clock::now();
                    if (info.first_text_ms < 0)
                        info.first_text_ms = std::chrono::duration_cast<std::chrono::milliseconds>(last_text - start).count();
                    info.characters += std::count_if(value.begin(), value.end(),
                                                     [](unsigned char c) { return (c & 0xc0) != 0x80; });
                    notify();
                }

                void dispatch()
                {
                    if (event == "error" || event == "response.failed" || event == "response.incomplete")
                    {
                        failure = TransportFailure::StreamFailed;
                        return;
                    }
                    if (data.empty()) return;
                    if (data == "[DONE]") { terminal = true; return; }
                    const Json doc = Json::parse(data, nullptr, false);
                    if (!doc.is_object()) { failure = TransportFailure::IncompleteStream; return; }
                    const std::string type = doc.value("type", event);
                    const Json &response = doc.contains("response") ? doc.at("response") : doc;
                    if (type == "error" || type == "response.failed" || type == "response.incomplete" ||
                        (response.contains("error") && !response.at("error").is_null()) ||
                        (response.contains("status") && (response.at("status") == "failed" ||
                                                         response.at("status") == "incomplete")))
                    {
                        failure = TransportFailure::StreamFailed;
                        return;
                    }
                    if (response.contains("model") && response["model"].is_string())
                    {
                        const auto &model = response["model"].get_ref<const std::string &>();
                        if (!model.empty() && (!info.reported_model || model != info.model) && model.size() <= 96)
                        {
                            info.model = model;
                            info.reported_model = true;
                            notify();
                        }
                    }
                    if (type == "response.output_text.delta")
                        text(doc.at("delta").get_ref<const std::string &>());
                    else if (type == "response.completed")
                    {
                        // Some providers send only a final snapshot, others send
                        // deltas AND that snapshot. Never concatenate both.
                        text(extractResponsesApiText(response), true);
                        terminal = true;
                    }
                    else if (doc.contains("choices") && doc["choices"].is_array() && !doc["choices"].empty())
                    {
                        const auto &choice = doc["choices"][0];
                        if (choice.contains("finish_reason") && !choice["finish_reason"].is_null() &&
                            choice["finish_reason"] != "stop")
                            failure = TransportFailure::StreamFailed;
                        else if (choice.contains("delta") && choice["delta"].contains("content") &&
                                 choice["delta"]["content"].is_string())
                            text(choice["delta"]["content"].get_ref<const std::string &>());
                    }
                }

                void consumeLine()
                {
                    if (line.empty())
                    {
                        dispatch();
                        data.clear();
                        event.clear();
                        return;
                    }
                    const auto colon = line.find(':');
                    if (colon == 0 || colon == std::string::npos) return; // comment / heartbeat
                    auto value = std::string_view(line).substr(colon + 1);
                    if (!value.empty() && value.front() == ' ') value.remove_prefix(1);
                    if (line.compare(0, colon, "event") == 0) event = value;
                    if (line.compare(0, colon, "data") == 0)
                    {
                        if (!data.empty()) data += '\n';
                        data += value;
                    }
                }

                bool receive(std::string_view chunk)
                {
                    transferred = true;
                    if (stop()) return false;
                    if (!classified && !info.model.empty())
                    {
                        // Accept JSON even when stream=true, and SSE from gateways
                        // which omit/mislabel Content-Type. Never parse error bodies as completions.
                        const auto p = chunk.find_first_not_of(" \r\n\t");
                        if (p == std::string_view::npos) return true;
                        long status = 0;
                        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
                        stream = status >= 200 && status < 300 && chunk[p] != '{' && chunk[p] != '[';
                        classified = true;
                    }
                    if (!stream) { body += chunk; return true; }
                    for (char c : chunk)
                    {
                        if (c != '\n') { line += c; continue; }
                        if (!line.empty() && line.back() == '\r') line.pop_back();
                        consumeLine();
                        line.clear();
                        if (terminal || failure != TransportFailure::None) return false;
                    }
                    return true;
                }
            };

            size_t curlWriteString(char *ptr, size_t size, size_t nmemb, void *userdata) noexcept
            {
                auto &progress = *static_cast<TransferProgress *>(userdata);
                const size_t bytes = size * nmemb;
                try { return progress.receive({ptr, bytes}) ? bytes : 0; }
                catch (...)
                {
                    progress.failure = TransportFailure::IncompleteStream;
                    return 0;
                }
            }

            int trackTransfer(void *data, curl_off_t, curl_off_t downloaded, curl_off_t, curl_off_t uploaded) noexcept
            {
                auto &progress = *static_cast<TransferProgress *>(data);
                if (uploaded || downloaded) progress.transferred = true;
                return progress.stop() ? 1 : 0;
            }
#endif

            std::string extractApiErrorMessage(const std::string &body)
            {
                try
                {
                    Json doc = Json::parse(body);
                    if (doc.contains("error"))
                    {
                        if (doc["error"].is_string()) return doc["error"].get<std::string>();
                        if (doc["error"].is_object() && doc["error"].contains("message") &&
                            doc["error"]["message"].is_string())
                        {
                            return doc["error"]["message"].get<std::string>();
                        }
                    }
                    if (doc.contains("detail") && doc["detail"].is_string())
                        return doc["detail"].get<std::string>();
                    if (doc.contains("message") && doc["message"].is_string())
                        return doc["message"].get<std::string>();
                }
                catch (...)
                {
                }
                return body.size() > 240 ? body.substr(0, 240) + "..." : body;
            }
        } // namespace

        LlmClient::LlmClient()
        {
            autoDiscover();
        }

        LlmClient::LlmClient(const LlmConfig &cfg) : cfg_(cfg)
        {
            if (cfg_.api_key.empty()) autoDiscover();
            else discovered_ = true;
        }

        LlmClient::~LlmClient()
        {
#if defined(GENESIS_ENABLE_CURL) && GENESIS_ENABLE_CURL
            std::lock_guard<std::mutex> lock(curl_mutex_);
            if (curl_handle_)
            {
                curl_easy_cleanup(static_cast<CURL *>(curl_handle_));
                curl_handle_ = nullptr;
            }
#endif
        }

        LlmClient::LlmClient(const LlmClient &other)
            : cfg_(other.cfg_), discovered_(other.discovered_)
        {
        }

        LlmClient &LlmClient::operator=(const LlmClient &other)
        {
            if (this != &other)
            {
                cfg_ = other.cfg_;
                discovered_ = other.discovered_;
            }
            return *this;
        }

        bool LlmClient::httpSupported()
        {
#if defined(GENESIS_ENABLE_CURL) && GENESIS_ENABLE_CURL
            return true;
#else
            return false;
#endif
        }

        std::string LlmClient::normalizeModelId(const std::string &model)
        {
            std::string m = trimWhitespace(model);
            return m.empty() ? "gpt-4.1" : m;
        }

        std::string LlmClient::selectBestModel(const std::vector<std::string> &models,
                                               const std::string &fallback)
        {
            if (models.empty()) return fallback;
            auto scoreModel = [](const std::string &id) -> int
            {
                const std::string l = toLowerCopy(id);
                int score = 0;
                if (l.find("gpt-5") != std::string::npos) score = 600;
                else if (l.find("gpt-4.1") != std::string::npos) score = 500;
                else if (l.find("gpt-4o") != std::string::npos) score = 450;
                else if (l.find("claude") != std::string::npos || l.find("sonnet") != std::string::npos) score = 400;
                else if (l.find("mini") == std::string::npos) score = 200;
                else score = 100;
                return score;
            };

            int best_score = -1;
            std::string best = fallback;
            for (const std::string &m : models)
            {
                const int sc = scoreModel(m);
                if (sc > best_score)
                {
                    best_score = sc;
                    best = m;
                }
            }
            return best_score > 0 ? best : models.front();
        }

        void LlmClient::autoDiscover(bool force)
        {
            if (discovered_ && !force && !cfg_.api_key.empty()) return;
            discovered_ = true;
            const char *url_env_name = nullptr;
            const std::string env_url = envFirstNonEmpty(
                {"GENESIS_LLM_BASE_URL", "OPENAI_BASE_URL"}, &url_env_name);
            const bool explicit_url = !env_url.empty() ||
                                      cfg_.base_url.find("127.0.0.1") != std::string::npos ||
                                      cfg_.base_url.find("localhost") != std::string::npos;
            if (!env_url.empty())
            {
                cfg_.base_url = trimTrailingSlash(env_url);
                cfg_.allow_fallback_domains = false;
            }

            const char *model_env_name = nullptr;
            const std::string env_model = envFirstNonEmpty(
                {"GENESIS_LLM_MODEL", "OPENAI_MODEL"}, &model_env_name);
            if (!env_model.empty())
                cfg_.model = normalizeModelId(env_model);

            // Discover local LLM gateway config from ~/.config/genesis-render/providers.local.json
            // or active provider in ~/.codex/config.toml.
            LocalProviderDiscovery local_prov;
            if (cfg_.allow_local_config &&
                cfg_.base_url.find("127.0.0.1") == std::string::npos &&
                cfg_.base_url.find("localhost") == std::string::npos)
            {
                local_prov = discoverLocalProvidersJson();
                if (!local_prov.found)
                    local_prov = discoverCodexProviderToml();
                if (local_prov.found)
                {
                    if (!explicit_url && !local_prov.base_url.empty() &&
                        (cfg_.base_url.empty() || cfg_.base_url == "https://api.openai.com/v1"))
                    {
                        cfg_.base_url = local_prov.base_url;
                        cfg_.allow_fallback_domains = false;
                    }
                    if (env_model.empty() && !local_prov.default_model.empty() &&
                        (cfg_.model.empty() || cfg_.model == "gpt-4.1"))
                    {
                        cfg_.model = local_prov.default_model;
                    }
                    if (local_prov.wire_api == "responses")
                    {
                        cfg_.protocol = WireProtocol::Responses;
                        cfg_.prefer_stream_responses = true;
                    }
                    if (cfg_.extra_headers.empty() && !local_prov.headers.empty())
                    {
                        cfg_.extra_headers = local_prov.headers;
                    }
                }
            }

            if (cfg_.api_key.empty())
            {
                const char *key_env_name = nullptr;
                const std::string env_key = envFirstNonEmpty(
                    {"GENESIS_LLM_API_KEY", "OPENAI_API_KEY"},
                    &key_env_name);
                if (!env_key.empty())
                {
                    cfg_.api_key = env_key;
                    cfg_.auth_source = std::string("env:") + (key_env_name ? key_env_name : "API_KEY");
                }
                else if (cfg_.allow_local_config)
                {
                    std::string codex_src;
                    std::string codex_tok = readCodexAccessToken(codex_src);

                    if (!local_prov.api_key.empty())
                    {
                        cfg_.api_key = local_prov.api_key;
                        cfg_.auth_source = local_prov.auth_source;
                        cfg_.secondary_bearer_token = std::move(codex_tok);
                    }
                    else if (!codex_tok.empty())
                    {
                        cfg_.api_key = std::move(codex_tok);
                        cfg_.auth_source = std::move(codex_src);
                    }
                }
            }
        }

        LlmClient::RawHttpResult LlmClient::performHttp(const std::string &method, const std::string &url,
                                                        const std::string &bearer_token, const std::string &json_body,
                                                        uint32_t timeout_sec, const std::string &model_id) const
        {
            RawHttpResult res;
#if defined(GENESIS_ENABLE_CURL) && GENESIS_ENABLE_CURL
            ensureCurlInit();

            auto runOnce = [&](const std::string &token) -> RawHttpResult
            {
                RawHttpResult r;
                std::lock_guard<std::mutex> lock(curl_mutex_);
                if (!curl_handle_)
                {
                    curl_handle_ = curl_easy_init();
                }
                CURL *curl = static_cast<CURL *>(curl_handle_);
                if (!curl)
                {
                    r.transport_failure = TransportFailure::Other;
                    r.error = "curl_easy_init failed";
                    return r;
                }
                // Reset request options while preserving DNS cache, TCP pool & TLS session tickets!
                curl_easy_reset(curl);
                r.body.reserve(16384);

                struct curl_slist *headers = nullptr;
                headers = curl_slist_append(headers, "Content-Type: application/json");
                headers = curl_slist_append(headers, model_id.empty() ? "Accept: application/json" :
                                             "Accept: application/json, text/event-stream");

                const bool is_local = (url.find("127.0.0.1") != std::string::npos ||
                                       url.find("localhost") != std::string::npos);
                if (!is_local)
                {
                    for (const auto &kv : cfg_.extra_headers)
                    {
                        const std::string hline = kv.first + ": " + kv.second;
                        headers = curl_slist_append(headers, hline.c_str());
                    }
                }

                if (!token.empty())
                {
                    const std::string auth_hdr = "Authorization: Bearer " + token;
                    headers = curl_slist_append(headers, auth_hdr.c_str());
                }

                curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
                curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
                curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, ""); // Enable gzip/deflate/br automatically
                TransferProgress progress{cfg_, curl, r.body, {model_id}};
                if (!model_id.empty()) progress.notify();
                curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteString);
                curl_easy_setopt(curl, CURLOPT_WRITEDATA, &progress);
                curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
                curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 8L);
                curl_easy_setopt(curl, CURLOPT_TIMEOUT, (long)std::max(4u, timeout_sec));
                curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
                curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
                curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, trackTransfer);
                curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &progress);

                if (method == "POST")
                {
                    curl_easy_setopt(curl, CURLOPT_POST, 1L);
                    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json_body.c_str());
                    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)json_body.size());
                }
                else
                {
                    curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
                }

                // On some libcurl builds REQUEST_SIZE is zero after a timeout
                // even if the server received the entire POST. Keep upload progress too.
                auto unsent = [&] {
                    long sent = -1, redirects = -1;
                    return !progress.transferred && r.body.empty() &&
                           curl_easy_getinfo(curl, CURLINFO_REQUEST_SIZE, &sent) == CURLE_OK && sent == 0 &&
                           curl_easy_getinfo(curl, CURLINFO_REDIRECT_COUNT, &redirects) == CURLE_OK && redirects == 0;
                };
                CURLcode code = curl_easy_perform(curl);
                // A dropped reply can still represent a billable completion. Only
                // retry transient failures where even the HTTP headers were not sent.
                if (cfg_.retry_connect_once && method == "POST" &&
                    (code == CURLE_COULDNT_CONNECT || code == CURLE_COULDNT_RESOLVE_HOST ||
                     code == CURLE_COULDNT_RESOLVE_PROXY) && unsent())
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(300));
                    code = cancellationRequested(cfg_) ? CURLE_ABORTED_BY_CALLBACK : curl_easy_perform(curl);
                }
                long status = 0;
                curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
                // A completed SSE event, not the eventual end of the HTTP body,
                // terminates the response. Only this intentional short write is OK.
                const bool completed = code == CURLE_WRITE_ERROR && progress.terminal &&
                                       status >= 200 && status < 300;
                if (progress.failure != TransportFailure::None)
                {
                    r.transport_failure = progress.failure;
                    r.error = "Model transfer stopped before completion";
                }
                else if (progress.stream && !progress.terminal && code == CURLE_OK)
                {
                    r.transport_failure = TransportFailure::IncompleteStream;
                    r.error = "Missing final model stream event";
                }
                else if (code == CURLE_OK || completed)
                {
                    r.transport_ok = true;
                    r.status_code = (int)status;
                    r.streamed = progress.stream;
                }
                else
                {
                    r.transport_failure = transportFailure(code, unsent());
                    r.error = curl_easy_strerror(code);
                }

                curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 1L);
                curl_easy_setopt(curl, CURLOPT_XFERINFODATA, nullptr);
                curl_easy_setopt(curl, CURLOPT_WRITEDATA, nullptr);
                curl_slist_free_all(headers);
                return r;
            };

            res = runOnce(bearer_token);
            if (res.transport_ok && (res.status_code == 401 || res.status_code == 403) &&
                !cfg_.secondary_bearer_token.empty() && cfg_.secondary_bearer_token != bearer_token)
            {
                RawHttpResult alt = runOnce(cfg_.secondary_bearer_token);
                if (alt.transport_ok && alt.status_code >= 200 && alt.status_code < 300)
                    return alt;
            }
#else
            (void)method;
            (void)url;
            (void)bearer_token;
            (void)json_body;
            (void)timeout_sec;
            (void)model_id;
            res.error = "HTTP client disabled in this build (GENESIS_ENABLE_CURL=0)";
#endif
            return res;
        }

        bool LlmClient::listModels(std::vector<std::string> &models_out,
                                   std::string *preferred_model_out,
                                   std::string *error_out)
        {
            models_out.clear();
            const std::string base = trimTrailingSlash(cfg_.base_url);
            if (base.empty())
            {
                if (error_out) *error_out = "base_url is empty";
                return false;
            }

            const uint32_t tsec = std::min(15u, std::max(4u, cfg_.timeout_seconds));
            std::vector<std::string> paths;
            if (endsWithV1(base)) paths = {base + "/models"};
            else paths = {base + "/v1/models", base + "/models"};

            RawHttpResult raw;
            for (const std::string &ep : paths)
            {
                raw = performHttp("GET", ep, cfg_.api_key, "", tsec);
                if (raw.transport_ok && raw.status_code >= 200 && raw.status_code < 300)
                    break;
                if (!raw.transport_ok || raw.status_code != 404)
                    break;
            }

            if (!raw.transport_ok || raw.status_code < 200 || raw.status_code >= 300)
            {
                // Fallback to ~/.codex/models_cache.json when the Responses gateway does not expose GET /models
            if (cfg_.allow_local_config &&
                    base.find("127.0.0.1") == std::string::npos &&
                    base.find("localhost") == std::string::npos)
                {
                    const char *home = std::getenv("HOME");
                    if (home && home[0] != '\0')
                    {
                        std::string cache_text;
                        if (ResourceIO::readFileText(std::string(home) + "/.codex/models_cache.json", cache_text) &&
                            !cache_text.empty())
                        {
                            try
                            {
                                Json cdoc = Json::parse(cache_text);
                                if (cdoc.contains("models") && cdoc["models"].is_array())
                                {
                                    for (const Json &m : cdoc["models"])
                                    {
                                        if (m.is_object() && m.contains("slug") && m["slug"].is_string())
                                            models_out.push_back(m["slug"].get<std::string>());
                                    }
                                }
                            }
                            catch (...)
                            {
                            }
                        }
                    }
                    if (!models_out.empty())
                    {
                        if (preferred_model_out)
                            *preferred_model_out = selectBestModel(models_out, cfg_.model);
                        return true;
                    }
                }
                if (!raw.transport_ok)
                {
                    if (error_out) *error_out = "GET models failed: " + raw.error;
                }
                else if (error_out)
                {
                    *error_out = "GET models HTTP " + std::to_string(raw.status_code) + ": " +
                                 extractApiErrorMessage(raw.body);
                }
                return false;
            }
            try
            {
                Json doc = Json::parse(raw.body);
                const Json *arr = nullptr;
                if (doc.is_array()) arr = &doc;
                else if (doc.contains("data") && doc["data"].is_array()) arr = &doc["data"];
                else if (doc.contains("models") && doc["models"].is_array()) arr = &doc["models"];
                if (arr)
                {
                    for (const Json &item : *arr)
                    {
                        if (item.is_string()) models_out.push_back(item.get<std::string>());
                        else if (item.is_object() && item.contains("id") && item["id"].is_string())
                            models_out.push_back(item["id"].get<std::string>());
                    }
                }
            }
            catch (const std::exception &ex)
            {
                if (error_out) *error_out = std::string("models JSON parse error: ") + ex.what();
                return false;
            }

            if (models_out.empty())
            {
                if (error_out) *error_out = "gateway returned 0 models";
                return false;
            }
                if (preferred_model_out)
                    *preferred_model_out = selectBestModel(models_out, normalizeModelId(cfg_.model));
            return true;
        }

        LlmResponse LlmClient::completeAgainstGateway(const std::string &base_url,
                                                      const std::string &model_id,
                                                      const std::vector<LlmMessage> &messages)
        {
            LlmResponse out;
            const std::string base = trimTrailingSlash(base_url);
            const auto started = std::chrono::steady_clock::now();

            auto wireMessage = [](const LlmMessage &m, bool responses) {
                Json message{{"role", m.role}, {"content", m.content}};
                if (m.role == "user" && !m.png_base64.empty())
                {
                    const std::string uri = "data:image/png;base64," + m.png_base64;
                    message["content"] = Json::array({
                        Json{{"type", responses ? "input_text" : "text"}, {"text", m.content}},
                        responses ? Json{{"type", "input_image"}, {"image_url", uri}}
                                  : Json{{"type", "image_url"}, {"image_url", Json{{"url", uri}}}}
                    });
                }
                return message;
            };

            auto accept = [&](RawHttpResult &raw, bool responses) -> bool
            {
                if (raw.streamed) out.text = std::move(raw.body);
                else
                {
                    const auto doc = Json::parse(raw.body, nullptr, false);
                    if (!doc.is_object())
                    {
                        out.error = "Invalid JSON in model response";
                        return false;
                    }
                    if ((doc.contains("status") && (doc["status"] == "incomplete" || doc["status"] == "failed")) ||
                        (doc.contains("choices") && doc["choices"].is_array() && !doc["choices"].empty() &&
                         doc["choices"][0].contains("finish_reason") && doc["choices"][0]["finish_reason"] == "length"))
                    {
                        out.error = "Model stopped before completing the response";
                        out.transport_failure = TransportFailure::StreamFailed;
                        return false;
                    }
                    out.text = responses ? extractResponsesApiText(doc) : extractChatCompletionText(doc);
                    if (!out.text.empty() && cfg_.on_progress)
                    {
                        LlmProgress info{model_id};
                        if (doc.contains("model") && doc["model"].is_string() && !doc["model"].get_ref<const std::string &>().empty())
                        {
                            info.model = doc["model"].get<std::string>();
                            info.reported_model = true;
                        }
                        info.first_text_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - started).count();
                        info.characters = std::count_if(out.text.begin(), out.text.end(),
                                                        [](unsigned char c) { return (c & 0xc0) != 0x80; });
                        try { cfg_.on_progress(info); } catch (...) {}
                    }
                }
                out.ok = !out.text.empty();
                out.error = out.ok ? "" : "Empty assistant content in " + out.wire_used;
                return out.ok;
            };

            auto tryChatCompletions = [&]() -> bool
            {
                Json payload;
                payload["model"] = model_id;
                payload["temperature"] = cfg_.temperature;
                payload["max_tokens"] = cfg_.max_tokens;
                payload["stream"] = cfg_.stream_chat;
                Json msgs = Json::array();
                for (const LlmMessage &m : messages)
                    msgs.push_back(wireMessage(m, false));
                payload["messages"] = std::move(msgs);

                std::vector<std::string> eps;
                if (endsWithV1(base)) eps = {base + "/chat/completions"};
                else eps = {base + "/v1/chat/completions", base + "/chat/completions"};

                for (const std::string &endpoint : eps)
                {
                    RawHttpResult raw = performHttp("POST", endpoint, cfg_.api_key, payload.dump(), cfg_.timeout_seconds, model_id);
                    out.http_status = raw.status_code;
                    out.resolved_url = endpoint;
                    out.resolved_model = model_id;
                    out.wire_used = "chat/completions";
                    out.transport_failure = raw.transport_failure;
                    if (!raw.transport_ok)
                    {
                        out.error = raw.error;
                        return false;
                    }
                    if (raw.status_code >= 200 && raw.status_code < 300) return accept(raw, false);
                    out.error = "HTTP " + std::to_string(raw.status_code) + ": " + extractApiErrorMessage(raw.body);
                    if (raw.status_code != 404) break;
                }
                return false;
            };

            auto tryResponsesApi = [&]() -> bool
            {
                const bool use_stream = cfg_.prefer_stream_responses;
                Json payload;
                payload["model"] = model_id;
                payload["store"] = false;
                payload["stream"] = use_stream;
                if (use_stream)
                    payload["reasoning"] = Json{{"effort", "low"}};
                std::string instructions;
                Json input_arr = Json::array();
                for (const LlmMessage &m : messages)
                {
                    if (m.role == "system")
                    {
                        if (!instructions.empty()) instructions += "\n\n";
                        instructions += m.content;
                    }
                    else
                    {
                        input_arr.push_back(wireMessage(m, true));
                    }
                }
                if (!instructions.empty()) payload["instructions"] = instructions;
                payload["input"] = std::move(input_arr);

                // Note: Codex wire_api="responses" appends "/responses" directly to base_url,
                // while OpenAI-style gateways expose "/v1/responses". Try both seamlessly!
                std::vector<std::string> eps;
                if (endsWithV1(base))
                    eps = {base + "/responses"};
                else if (cfg_.prefer_stream_responses)
                    eps = {base + "/responses", base + "/v1/responses"};
                else
                    eps = {base + "/v1/responses", base + "/responses"};

                for (const std::string &endpoint : eps)
                {
                    RawHttpResult raw = performHttp("POST", endpoint, cfg_.api_key, payload.dump(), cfg_.timeout_seconds, model_id);
                    // Some Codex /responses gateways mandate `stream: true` (SSE); handle automatically!
                    if (raw.transport_ok && raw.status_code == 400 && !payload["stream"].get<bool>() &&
                        (raw.body.find("Stream must be set to true") != std::string::npos ||
                         raw.body.find("stream must be set to true") != std::string::npos))
                    {
                        payload["stream"] = true;
                        raw = performHttp("POST", endpoint, cfg_.api_key, payload.dump(), cfg_.timeout_seconds, model_id);
                    }
                    out.http_status = raw.status_code;
                    out.resolved_url = endpoint;
                    out.resolved_model = model_id;
                    out.wire_used = "responses";
                    out.transport_failure = raw.transport_failure;
                    if (!raw.transport_ok)
                    {
                        out.error = raw.error;
                        return false;
                    }
                    if (raw.status_code >= 200 && raw.status_code < 300) return accept(raw, true);
                    out.error = "HTTP " + std::to_string(raw.status_code) + ": " + extractApiErrorMessage(raw.body);
                    if (raw.status_code != 404) break;
                }
                return false;
            };

            if (cfg_.protocol == WireProtocol::Responses)
            {
                tryResponsesApi();
                return out;
            }
            if (cfg_.protocol == WireProtocol::ChatCompletions)
            {
                tryChatCompletions();
                return out;
            }

            const bool prefer_responses = cfg_.prefer_stream_responses;
            if (prefer_responses)
            {
                if (tryResponsesApi()) return out;
                if (out.http_status == 400 || out.http_status == 404 || out.http_status == 405 || out.http_status == 422)
                {
                    const std::string first_err = out.error;
                    if (tryChatCompletions()) return out;
                    if (out.error.empty()) out.error = first_err;
                }
                return out;
            }

            if (tryChatCompletions()) return out;
            if (out.http_status == 400 || out.http_status == 404 || out.http_status == 405 || out.http_status == 422)
            {
                const std::string first_err = out.error;
                if (tryResponsesApi()) return out;
                if (out.error.empty()) out.error = first_err;
            }
            return out;
        }

        LlmResponse LlmClient::complete(const std::vector<LlmMessage> &messages)
        {
            const auto t0 = std::chrono::steady_clock::now();
            const std::string raw_trimmed_model = trimWhitespace(cfg_.model);
            const std::string normalized_model = normalizeModelId(cfg_.model);

            std::vector<std::string> candidate_gateways;
            candidate_gateways.push_back(trimTrailingSlash(cfg_.base_url));

            LlmResponse last;
            for (const std::string &gw : candidate_gateways)
            {
                std::string requested_model = normalized_model;
                last = completeAgainstGateway(gw, requested_model, messages);
                if (last.ok)
                {
                    cfg_.base_url = gw;
                    break;
                }

                // Image requests must stay on the explicitly selected model.
                if (std::any_of(messages.begin(), messages.end(), [](const auto &m) { return !m.png_base64.empty(); }))
                    break;
                // If model ID was rejected (400/404), query /models or try common Sol model slugs
                if (last.http_status == 400 || last.http_status == 404)
                {
                    const std::string saved_url = cfg_.base_url;
                    cfg_.base_url = gw;
                    std::vector<std::string> models;
                    std::string best_model;
                    if (listModels(models, &best_model) && !best_model.empty() && best_model != requested_model)
                    {
                        GEN_LOG_INFO("[AI] Resolved gateway model '%s' -> '%s' on %s",
                                     requested_model.c_str(), best_model.c_str(), gw.c_str());
                        LlmResponse retry = completeAgainstGateway(gw, best_model, messages);
                        if (retry.ok || (retry.http_status != 400 && retry.http_status != 404))
                        {
                            if (retry.ok) cfg_.model = best_model;
                            last = std::move(retry);
                            break;
                        }
                    }
                    else if (gw.find("127.0.0.1") == std::string::npos &&
                             gw.find("localhost") == std::string::npos)
                    {
                        std::vector<std::string> alt_models = {"gpt-4.1", "gpt-4o"};
                        const LocalProviderDiscovery toml_disc = discoverCodexProviderToml();
                        if (!toml_disc.default_model.empty())
                            alt_models.insert(alt_models.begin(), toml_disc.default_model);
                        for (const std::string &alt_m : alt_models)
                        {
                            if (alt_m.empty() || requested_model == alt_m) continue;
                            LlmResponse retry = completeAgainstGateway(gw, alt_m, messages);
                            if (retry.ok || (retry.http_status != 400 && retry.http_status != 404))
                            {
                                if (retry.ok) cfg_.model = alt_m;
                                last = std::move(retry);
                                break;
                            }
                        }
                        if (last.ok) break;
                    }
                    cfg_.base_url = saved_url;
                }

                if (last.http_status == 0 && !cfg_.allow_fallback_domains)
                    break;
            }

            const auto t1 = std::chrono::steady_clock::now();
            last.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
            return last;
        }
    } // namespace AI
} // namespace Genesis
