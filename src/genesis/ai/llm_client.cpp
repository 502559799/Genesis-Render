/*
 * Genesis Render - TTADK / LLMBox (6.1 sol) HTTP client implementation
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

            // Reads ByteDance SSO token from `~/.ttadk/auth.json` (both v1 nested
            // `credentials.BYTEDANCE_SSO_TOKEN.value` and flat string formats).
            std::string readTtadkAuthToken(std::string &source_out)
            {
                const char *home = std::getenv("HOME");
                if (!home || home[0] == '\0') return {};

                const std::string auth_path = std::string(home) + "/.ttadk/auth.json";
                std::string text;
                if (!ResourceIO::readFileText(auth_path, text) || text.empty()) return {};

                try
                {
                    Json doc = Json::parse(text);
                    if (doc.contains("credentials") && doc["credentials"].is_object())
                    {
                        const Json &creds = doc["credentials"];
                        for (const char *key : {"BYTEDANCE_SSO_TOKEN", "LLMBOX_API_KEY", "OPENAI_API_KEY"})
                        {
                            if (creds.contains(key))
                            {
                                if (creds[key].is_string() && !creds[key].get<std::string>().empty())
                                {
                                    source_out = std::string("~/.ttadk/auth.json:credentials.") + key;
                                    return creds[key].get<std::string>();
                                }
                                if (creds[key].is_object() && creds[key].contains("value") &&
                                    creds[key]["value"].is_string())
                                {
                                    std::string tok = creds[key]["value"].get<std::string>();
                                    if (!tok.empty())
                                    {
                                        source_out = std::string("~/.ttadk/auth.json:credentials.") + key;
                                        return tok;
                                    }
                                }
                            }
                        }
                    }
                    for (const char *key : {"BYTEDANCE_SSO_TOKEN", "llmbox_api_key", "api_key", "token", "access_token"})
                    {
                        if (doc.contains(key) && doc[key].is_string())
                        {
                            std::string tok = doc[key].get<std::string>();
                            if (!tok.empty())
                            {
                                source_out = std::string("~/.ttadk/auth.json:") + key;
                                return tok;
                            }
                        }
                    }
                }
                catch (...)
                {
                }
                return {};
            }

            // Reads OpenAI/Codex access token from `~/.codex/auth.json` when TTADK
            // configures `requires_openai_auth = true` on its LLMBox provider.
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

            struct TtadkProviderDiscovery
            {
                bool found = false;
                std::string base_url;
                std::string wire_api;
                std::string default_model;
                bool requires_openai_auth = false;
                std::vector<std::pair<std::string, std::string>> headers;
            };

            // Parses `~/.codex/config.toml` for `[model_providers.ttadk_app]` or
            // `[model_providers.llmbox]` and its `.http_headers` table managed by TTADK.
            TtadkProviderDiscovery discoverCodexProviderToml()
            {
                TtadkProviderDiscovery out;
                const char *home = std::getenv("HOME");
                if (!home || home[0] == '\0') return out;

                const std::string path = std::string(home) + "/.codex/config.toml";
                std::string text;
                if (!ResourceIO::readFileText(path, text) || text.empty()) return out;

                std::istringstream iss(text);
                std::string line;
                std::string current_section;
                std::string active_provider_prefix;

                while (std::getline(iss, line))
                {
                    const size_t hash_pos = line.find('#');
                    // Only strip '#' comments outside quotes
                    if (hash_pos != std::string::npos && line.find('"') == std::string::npos)
                        line = line.substr(0, hash_pos);
                    line = trimWhitespace(line);
                    if (line.empty()) continue;

                    if (line.front() == '[' && line.back() == ']')
                    {
                        current_section = trimWhitespace(line.substr(1, line.size() - 2));
                        const std::string low_sec = toLowerCopy(current_section);
                        if (low_sec == "model_providers.ttadk_app" || low_sec == "model_providers.llmbox")
                        {
                            active_provider_prefix = current_section;
                            out.found = true;
                        }
                        continue;
                    }

                    if (current_section.empty())
                    {
                        const size_t eq_top = line.find('=');
                        if (eq_top != std::string::npos)
                        {
                            const std::string k = trimWhitespace(line.substr(0, eq_top));
                            const std::string v = unquoteTomlString(line.substr(eq_top + 1));
                            if (k == "model" && !v.empty()) out.default_model = v;
                        }
                        continue;
                    }

                    if (active_provider_prefix.empty()) continue;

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

            size_t curlWriteString(void *ptr, size_t size, size_t nmemb, void *userdata)
            {
                const size_t bytes = size * nmemb;
                auto *out = static_cast<std::string *>(userdata);
                out->append(static_cast<const char *>(ptr), bytes);
                return bytes;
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

            std::string extractResponsesSseText(const std::string &sse_body)
            {
                std::string deltas;
                std::string completed_text;
                std::istringstream iss(sse_body);
                std::string line;
                while (std::getline(iss, line))
                {
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (line.rfind("data:", 0) != 0) continue;
                    const std::string json_part = trimWhitespace(line.substr(5));
                    if (json_part.empty() || json_part == "[DONE]") continue;
                    try
                    {
                        Json ev = Json::parse(json_part);
                        const std::string etype = ev.contains("type") && ev["type"].is_string()
                                                      ? ev["type"].get<std::string>()
                                                      : "";
                        if (etype == "response.output_text.delta" && ev.contains("delta") && ev["delta"].is_string())
                        {
                            deltas += ev["delta"].get<std::string>();
                        }
                        else if (etype == "response.completed" && ev.contains("response") && ev["response"].is_object())
                        {
                            completed_text = extractResponsesApiText(ev["response"]);
                        }
                    }
                    catch (...)
                    {
                    }
                }
                return !deltas.empty() ? deltas : completed_text;
            }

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
            const std::string low = toLowerCopy(m);
            if (low.rfind("llmbox/", 0) == 0)
                m = m.substr(7);
            if (m == "6.1sol" || m == "6.1-sol" || m == "6.1 sol")
                return "gpt-6.1-sol";
            return m.empty() ? "gpt-6.1-sol" : m;
        }

        std::string LlmClient::selectBest61SolModel(const std::vector<std::string> &models,
                                                    const std::string &fallback)
        {
            if (models.empty()) return fallback;
            auto scoreModel = [](const std::string &id) -> int
            {
                const std::string l = toLowerCopy(id);
                int score = 0;
                if (l.find("6.1") != std::string::npos && l.find("sol") != std::string::npos)
                {
                    score = 1000;
                    if (l == "llmbox/gpt-6.1-sol") score += 80;
                    else if (l == "gpt-6.1-sol" || l == "6.1-sol") score += 50;
                    if (l.find("high") != std::string::npos) score += 30;
                }
                else if (l.find("6") != std::string::npos && l.find("sol") != std::string::npos)
                {
                    score = 800;
                }
                else if (l.find("sol") != std::string::npos)
                {
                    score = 650;
                    if (l.find("5.6") != std::string::npos) score += 40;
                }
                else if (l.find("gpt-6") != std::string::npos)
                {
                    score = 500;
                }
                else if (l.find("gpt-5") != std::string::npos)
                {
                    score = 400;
                }
                else if (l.find("claude") != std::string::npos || l.find("sonnet") != std::string::npos)
                {
                    score = 300;
                }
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
                {"GENESIS_LLM_BASE_URL", "TTADK_LLMBOX_URL", "LLMBOX_BASE_URL", "OPENAI_BASE_URL"}, &url_env_name);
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
                {"GENESIS_LLM_MODEL", "TTADK_MODEL", "LLMBOX_MODEL"}, &model_env_name);
            if (!env_model.empty())
                cfg_.model = normalizeModelId(env_model);

            // Discover TTADK-managed LLMBox provider & headers from ~/.codex/config.toml
            TtadkProviderDiscovery codex_prov;
            if (cfg_.allow_ttadk_auth_file &&
                cfg_.base_url.find("127.0.0.1") == std::string::npos &&
                cfg_.base_url.find("localhost") == std::string::npos)
            {
                codex_prov = discoverCodexProviderToml();
                if (codex_prov.found)
                {
                    if (!explicit_url && !codex_prov.base_url.empty() &&
                        (cfg_.base_url.empty() || cfg_.base_url == "https://llmbox.bytedance.net"))
                    {
                        cfg_.base_url = codex_prov.base_url;
                        cfg_.allow_fallback_domains = false;
                        if (env_model.empty() && cfg_.model == "gpt-6.1-sol")
                            cfg_.model = "llmbox/gpt-6.1-sol";
                    }
                    if (cfg_.extra_headers.empty() && !codex_prov.headers.empty())
                    {
                        cfg_.extra_headers = codex_prov.headers;
                    }
                }
            }

            if (cfg_.api_key.empty())
            {
                const char *key_env_name = nullptr;
                const std::string env_key = envFirstNonEmpty(
                    {"GENESIS_LLM_API_KEY", "LLMBOX_API_KEY", "TTADK_API_KEY", "BYTEDANCE_SSO_TOKEN", "OPENAI_API_KEY"},
                    &key_env_name);
                if (!env_key.empty())
                {
                    cfg_.api_key = env_key;
                    cfg_.auth_source = std::string("env:") + (key_env_name ? key_env_name : "API_KEY");
                }
                else if (cfg_.allow_ttadk_auth_file)
                {
                    std::string sso_src, codex_src;
                    std::string sso_tok = readTtadkAuthToken(sso_src);
                    std::string codex_tok = readCodexAccessToken(codex_src);

                    if (codex_prov.requires_openai_auth && !codex_tok.empty())
                    {
                        cfg_.api_key = std::move(codex_tok);
                        cfg_.auth_source = std::move(codex_src);
                        cfg_.secondary_bearer_token = std::move(sso_tok);
                    }
                    else if (!sso_tok.empty())
                    {
                        cfg_.api_key = std::move(sso_tok);
                        cfg_.auth_source = std::move(sso_src);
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
                                                        uint32_t timeout_sec) const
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
                    r.error = "curl_easy_init failed";
                    return r;
                }
                // Reset request options while preserving DNS cache, TCP pool & TLS session tickets!
                curl_easy_reset(curl);
                r.body.reserve(16384);

                struct curl_slist *headers = nullptr;
                headers = curl_slist_append(headers, "Content-Type: application/json");
                headers = curl_slist_append(headers, "Accept: application/json");

                bool has_x_source = false;
                const bool is_local = (url.find("127.0.0.1") != std::string::npos ||
                                       url.find("localhost") != std::string::npos);
                if (!is_local)
                {
                    for (const auto &kv : cfg_.extra_headers)
                    {
                        if (toLowerCopy(kv.first) == "x-source") has_x_source = true;
                        const std::string hline = kv.first + ": " + kv.second;
                        headers = curl_slist_append(headers, hline.c_str());
                    }
                }
                if (!has_x_source)
                    headers = curl_slist_append(headers, "x-source: ttadk");

                if (!token.empty())
                {
                    const std::string auth_hdr = "Authorization: Bearer " + token;
                    headers = curl_slist_append(headers, auth_hdr.c_str());
                }

                curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
                curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
                curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, ""); // Enable gzip/deflate/br automatically
                curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteString);
                curl_easy_setopt(curl, CURLOPT_WRITEDATA, &r.body);
                curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
                curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 8L);
                curl_easy_setopt(curl, CURLOPT_TIMEOUT, (long)std::max(4u, timeout_sec));
                curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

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

                const CURLcode code = curl_easy_perform(curl);
                if (code == CURLE_OK)
                {
                    long status = 0;
                    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
                    r.transport_ok = true;
                    r.status_code = (int)status;
                }
                else
                {
                    r.error = curl_easy_strerror(code);
                }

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
            res.error = "HTTP client disabled in this build (GENESIS_ENABLE_CURL=0)";
#endif
            return res;
        }

        bool LlmClient::listModels(std::vector<std::string> &models_out,
                                   std::string *preferred_61_sol_out,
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
                if (cfg_.allow_ttadk_auth_file &&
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
                        if (preferred_61_sol_out)
                            *preferred_61_sol_out = selectBest61SolModel(models_out, cfg_.model);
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
            if (preferred_61_sol_out)
                *preferred_61_sol_out = selectBest61SolModel(models_out, normalizeModelId(cfg_.model));
            return true;
        }

        LlmResponse LlmClient::completeAgainstGateway(const std::string &base_url,
                                                      const std::string &model_id,
                                                      const std::vector<LlmMessage> &messages)
        {
            LlmResponse out;
            const std::string base = trimTrailingSlash(base_url);

            auto tryChatCompletions = [&]() -> bool
            {
                Json payload;
                payload["model"] = model_id;
                payload["temperature"] = cfg_.temperature;
                payload["max_tokens"] = cfg_.max_tokens;
                payload["stream"] = false;
                Json msgs = Json::array();
                for (const LlmMessage &m : messages)
                    msgs.push_back(Json{{"role", m.role}, {"content", m.content}});
                payload["messages"] = std::move(msgs);

                std::vector<std::string> eps;
                if (endsWithV1(base)) eps = {base + "/chat/completions"};
                else eps = {base + "/v1/chat/completions", base + "/chat/completions"};

                for (const std::string &endpoint : eps)
                {
                    RawHttpResult raw = performHttp("POST", endpoint, cfg_.api_key, payload.dump(), cfg_.timeout_seconds);
                    out.http_status = raw.status_code;
                    out.resolved_url = endpoint;
                    out.resolved_model = model_id;
                    out.wire_used = "chat/completions";
                    if (!raw.transport_ok)
                    {
                        out.error = raw.error;
                        return false;
                    }
                    if (raw.status_code >= 200 && raw.status_code < 300)
                    {
                        try
                        {
                            Json doc = Json::parse(raw.body);
                            out.text = extractChatCompletionText(doc);
                            if (!out.text.empty())
                            {
                                out.ok = true;
                                return true;
                            }
                            out.error = "empty assistant content in chat/completions";
                        }
                        catch (const std::exception &ex)
                        {
                            out.error = std::string("JSON parse error: ") + ex.what();
                        }
                        return false;
                    }
                    out.error = "HTTP " + std::to_string(raw.status_code) + ": " + extractApiErrorMessage(raw.body);
                    if (raw.status_code != 404) break;
                }
                return false;
            };

            auto tryResponsesApi = [&]() -> bool
            {
                const bool is_llmbox_global = (base.find("llmbox-global.byteintl.net") != std::string::npos);
                Json payload;
                payload["model"] = model_id;
                payload["store"] = false;
                payload["stream"] = is_llmbox_global;
                if (is_llmbox_global)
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
                        input_arr.push_back(Json{{"role", m.role}, {"content", m.content}});
                    }
                }
                if (!instructions.empty()) payload["instructions"] = instructions;
                payload["input"] = std::move(input_arr);

                // Note: Codex wire_api="responses" appends "/responses" directly to base_url,
                // while OpenAI-style gateways expose "/v1/responses". Try both seamlessly!
                std::vector<std::string> eps;
                if (endsWithV1(base))
                    eps = {base + "/responses"};
                else if (base.find("llmbox-global.byteintl.net") != std::string::npos)
                    eps = {base + "/responses", base + "/v1/responses"};
                else
                    eps = {base + "/v1/responses", base + "/responses"};

                for (const std::string &endpoint : eps)
                {
                    RawHttpResult raw = performHttp("POST", endpoint, cfg_.api_key, payload.dump(), cfg_.timeout_seconds);
                    // Some Codex /responses gateways mandate `stream: true` (SSE); handle automatically!
                    if (raw.transport_ok && raw.status_code == 400 &&
                        (raw.body.find("Stream must be set to true") != std::string::npos ||
                         raw.body.find("stream must be set to true") != std::string::npos))
                    {
                        payload["stream"] = true;
                        raw = performHttp("POST", endpoint, cfg_.api_key, payload.dump(), cfg_.timeout_seconds);
                    }
                    out.http_status = raw.status_code;
                    out.resolved_url = endpoint;
                    out.resolved_model = model_id;
                    out.wire_used = "responses";
                    if (!raw.transport_ok)
                    {
                        out.error = raw.error;
                        return false;
                    }
                    if (raw.status_code >= 200 && raw.status_code < 300)
                    {
                        if (payload["stream"].get<bool>() || raw.body.find("data:") == 0 ||
                            raw.body.find("\ndata:") != std::string::npos)
                        {
                            out.text = extractResponsesSseText(raw.body);
                            if (!out.text.empty())
                            {
                                out.ok = true;
                                return true;
                            }
                        }
                        try
                        {
                            Json doc = Json::parse(raw.body);
                            out.text = extractResponsesApiText(doc);
                            if (!out.text.empty())
                            {
                                out.ok = true;
                                return true;
                            }
                            out.error = "empty output_text in responses";
                        }
                        catch (const std::exception &ex)
                        {
                            out.error = std::string("JSON parse error: ") + ex.what();
                        }
                        return false;
                    }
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

            // WireProtocol::Auto: on llmbox-global (Codex wire_api="responses"), try
            // Responses first then ChatCompletions; on standard gateways try ChatCompletions
            // first then Responses.
            const bool prefer_responses = (base.find("llmbox-global.byteintl.net") != std::string::npos);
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
            if (out.http_status == 400 || out.http_status == 404 || out.http_status == 405 || out.http_status == 422 ||
                (out.http_status >= 200 && out.http_status < 300))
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
            if (cfg_.allow_fallback_domains &&
                cfg_.base_url.find("127.0.0.1") == std::string::npos &&
                cfg_.base_url.find("localhost") == std::string::npos)
            {
                for (const char *alt : {"https://llmbox-global.byteintl.net",
                                        "https://llmbox.bytedance.net",
                                        "https://llmbox.tiktok-row.net"})
                {
                    if (std::find(candidate_gateways.begin(), candidate_gateways.end(), alt) ==
                        candidate_gateways.end())
                    {
                        candidate_gateways.push_back(alt);
                    }
                }
            }

            LlmResponse last;
            for (const std::string &gw : candidate_gateways)
            {
                const bool is_llmbox_global = (gw.find("llmbox-global.byteintl.net") != std::string::npos);
                std::string requested_model = normalized_model;
                if (is_llmbox_global)
                {
                    if (toLowerCopy(raw_trimmed_model).rfind("llmbox/", 0) == 0)
                        requested_model = raw_trimmed_model;
                    else if (normalized_model == "gpt-6.1-sol")
                        requested_model = "llmbox/gpt-6.1-sol";
                }
                last = completeAgainstGateway(gw, requested_model, messages);
                if (last.ok)
                {
                    cfg_.base_url = gw;
                    break;
                }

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
                        if (retry.ok)
                        {
                            cfg_.model = best_model;
                            last = std::move(retry);
                            break;
                        }
                    }
                    else if (gw.find("127.0.0.1") == std::string::npos &&
                             gw.find("localhost") == std::string::npos)
                    {
                        // Try known TTADK Sol / GPT-6 model slugs (plus ~/.codex/config.toml model) when /models is not exposed
                        std::vector<std::string> alt_models = {"gpt-6.1-sol-high", "6.1-sol", "gpt-5.6-sol", "gpt-6.2-astra"};
                        const TtadkProviderDiscovery toml_disc = discoverCodexProviderToml();
                        if (!toml_disc.default_model.empty())
                            alt_models.insert(alt_models.begin(), toml_disc.default_model);
                        for (const std::string &alt_m : alt_models)
                        {
                            if (alt_m.empty() || requested_model == alt_m) continue;
                            LlmResponse retry = completeAgainstGateway(gw, alt_m, messages);
                            if (retry.ok)
                            {
                                cfg_.model = alt_m;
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
