#include "editor/core/studio_agent.hpp"
#include "editor/core/studio_process.hpp"
#include "ai/llm_client.hpp"
#include "external/json.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>
#include <string_view>

namespace Genesis::Editor::Studio
{
    namespace fs = std::filesystem;
    using Json = nlohmann::json;

    namespace
    {
        using Clock = std::chrono::steady_clock;

        unsigned modelTimeout(const char *name, unsigned fallback, unsigned minimum)
        {
            const char *setting = std::getenv(name);
            if (!setting || !*setting) return fallback;
            const auto *end = setting + std::string_view(setting).size();
            unsigned seconds = 0;
            const auto parsed = std::from_chars(setting, end, seconds);
            if (parsed.ec != std::errc{} || parsed.ptr != end || seconds < minimum || seconds > 360)
                throw std::runtime_error(std::string(name) + " must be " + std::to_string(minimum) + " to 360 seconds.");
            return seconds;
        }

        bool displayableModel(const std::string &name)
        {
            return !name.empty() && name.size() <= 96 && name[0] != '/' && name.rfind("sk-", 0) != 0 &&
                   name.find("//") == std::string::npos &&
                   name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-:/") == std::string::npos;
        }

        std::string modelLabel(const AI::LlmProgress &info)
        {
            if (!displayableModel(info.model)) return "Model: custom";
            return (info.reported_model ? "Reported model: " : "Requested model: ") + info.model;
        }

        std::string configuredModel()
        {
            // Local discovery only. Never probe the LLM, or send its configuration to Python.
            try
            {
                const AI::LlmClient client;
                const auto &cfg = client.config();
                const bool show = displayableModel(cfg.model) && cfg.model != cfg.api_key &&
                                  cfg.model != cfg.secondary_bearer_token;
                return (show ? cfg.model : "custom") + (client.hasCredentials() ? "" : " (no credentials)");
            }
            catch (...) { return "unavailable"; }
        }

        std::string reviewText(const Json &msg, const char *key)
        {
            auto text = msg.at(key).get<std::string>();
            if (text.find_first_not_of(" \t\r\n") == std::string::npos || text.find('\0') != std::string::npos)
                throw std::runtime_error("Invalid Studio review text.");
            return text;
        }

        bool canRetry(const AI::LlmResponse &reply)
        {
            using Failure = AI::TransportFailure;
            switch (reply.transport_failure)
            {
            case Failure::Dns: case Failure::ProxyDns: case Failure::Connect: case Failure::ConnectTimeout:
            case Failure::FirstTextTimeout: case Failure::IdleTimeout: case Failure::ResponseTimeout:
            case Failure::IncompleteStream: case Failure::Disconnected: case Failure::StreamFailed:
                return true;
            default:
                return reply.http_status == 408 || reply.http_status == 429 || reply.http_status >= 500;
            }
        }

        // Do not put raw gateway responses, headers, URLs or exception text in the UI/log.
        std::string failureReason(const AI::LlmResponse &reply)
        {
            using Failure = AI::TransportFailure;
            switch (reply.transport_failure)
            {
            case Failure::InvalidUrl: return "Invalid model endpoint. Check GENESIS_LLM_BASE_URL.";
            case Failure::Dns: return "DNS lookup failed for the model endpoint. Check the URL and network.";
            case Failure::ProxyDns: return "DNS lookup failed for the proxy. Check proxy settings.";
            case Failure::Connect: return "Could not connect to the model service. Check the endpoint and proxy.";
            case Failure::ConnectTimeout: return "Connection timed out before the model request was sent.";
            case Failure::ResponseTimeout: return "Model response timed out (total request limit).";
            case Failure::FirstTextTimeout: return "Timed out waiting for the first model text.";
            case Failure::IdleTimeout: return "Model stream stalled after partial output (idle timeout).";
            case Failure::IncompleteStream: return "Model stream ended without a complete response.";
            case Failure::StreamFailed: return "Model reported a failed or incomplete response. Partial output discarded.";
            case Failure::Tls: return "TLS connection failed. Check the model endpoint and certificate settings.";
            case Failure::Disconnected: return "Connection closed before the full model response arrived.";
            case Failure::Cancelled: return "Model request cancelled.";
            case Failure::Other: return "Model transport failed. Check the network and proxy.";
            case Failure::None: break;
            }
            const int code = reply.http_status;
            if (code == 0) return "No HTTP response from the model service.";
            const std::string status = "HTTP " + std::to_string(code) + ": ";
            if (code == 401 || code == 403) return status + "Check model credentials and permissions.";
            if (code == 429) return status + "Rate limit or quota reached. Check the provider limits.";
            if (code == 408 || code == 504) return status + "The model gateway timed out.";
            if (code >= 500) return status + "The model service failed. Try again later.";
            if (code >= 200 && code < 300) return status + "The model returned an empty or unsupported response.";
            return status + "Check the configured model, endpoint and request format.";
        }
    }

    AgentTask::AgentTask(std::string project, bool is_new, std::string backend, bool external_art, bool visual_review,
                         bool external_3d, bool auto_rig, bool keep_checks, bool assembly_review, UI ui)
        : root(std::move(project)), create(is_new), backend_(std::move(backend)),
          external_art_(external_art), visual_review_(visual_review), external_3d_(external_3d),
          auto_rig_(external_3d && auto_rig), keep_checks_(keep_checks),
          assembly_review_(visual_review && assembly_review), ui_(ui) {}

    AgentTask::~AgentTask()
    {
        std::error_code ec;
        if (!work_.empty()) fs::remove_all(work_, ec);
    }

    std::vector<std::string> AgentTask::progress() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto lines = log_;
        if (model_started_ != Clock::time_point{})
        {
            const auto now = Clock::now();
            const auto elapsed = [now](Clock::time_point start) {
                return std::to_string(std::chrono::duration_cast<std::chrono::seconds>(now - start).count()) + "s";
            };
            lines.push_back(model_status_ + "  /  elapsed " + elapsed(model_started_) +
                            (last_text_ == Clock::time_point{} ? "  /  waiting for first text" :
                             "  /  last text " + elapsed(last_text_) + " ago"));
        }
        return lines;
    }

    AgentTask::Result AgentTask::run(Op op, const std::string &prompt, const std::string &base,
                                     bool benchmark, const Complete &complete)
    {
        Result result;
        const bool approve = op == Op::Approve;
        const bool local_background = op == Op::LocalBackground;
        const bool plan = op == Op::Plan;
        const bool accept_design = op == Op::AcceptDesign;
        const bool resume = op == Op::Resume || local_background || approve || accept_design;
        const bool generate = op == Op::Generate || plan || resume;
        const bool query = op == Op::Providers;
        const bool allowed = local_background ? next_.op == Op::Resume && next_.can_local_background : next_.op == op;
        if ((resume || op == Op::Apply) && !allowed)
        {
            result.error = approve ? "Review a new asset quote before approving." :
                           local_background ? "No local background option for this draft." :
                           resume ? "No paused draft to resume." : "No verified draft to apply.";
            return result;
        }
        const bool quote_only = local_background || (op == Op::Resume && next_.check_original);
        // Consume both retry choices or the approval before dispatch, even on failure.
        if (generate || op == Op::Verify || op == Op::Undo || op == Op::Redo) next_ = {};
        try
        {
            if (!fs::is_regular_file(GENESIS_STUDIO_WORKER))
                throw std::runtime_error("Cannot find tools/studio_agent.py. Rebuild the Editor from this checkout.");
            if (generate || op == Op::Verify)
            {
                if (!fs::is_regular_file(GENESIS_STUDIO_PLAYER))
                    throw std::runtime_error("Build GenesisPlayer with GENESIS_BUILD_TOOLS=ON first.");
            }
            if (!query && work_.empty())
            {
                std::random_device rng;
                const auto dir = fs::temp_directory_path() / ("genesis-agent-" + std::to_string(rng()) + "-" + std::to_string(rng()));
                if (!fs::create_directory(dir)) throw std::runtime_error("Cannot create the Studio scratch directory.");
                work_ = dir.string();
                fs::permissions(dir, fs::perms::owner_all, fs::perm_options::replace);
            }
            std::unique_ptr<AI::LlmClient> client;
            // Leave time for the worker to checkpoint a failed model step before
            // its independent hard deadline stops the entire process group.
            const auto timeout = approve ? approvedAssetTimeout : workerTimeout;
            const auto worker_limit = Clock::now() + timeout - std::chrono::seconds(5);
            auto request_limit = worker_limit;
            if (generate && !quote_only && !complete)
            {
                client = std::make_unique<AI::LlmClient>();
                auto &config = client->config();
                config.max_tokens = 10000;
                config.stream_chat = true;
                config.timeout_seconds = modelTimeout("GENESIS_STUDIO_MODEL_TIMEOUT", 360, 4);
                config.first_text_timeout_seconds = modelTimeout("GENESIS_STUDIO_FIRST_TEXT_TIMEOUT", 180, 1);
                config.idle_timeout_seconds = modelTimeout("GENESIS_STUDIO_IDLE_TIMEOUT", 60, 1);
                config.retry_connect_once = true;
                config.should_cancel = [this, &request_limit] {
                    return cancelled_.load() || Clock::now() >= request_limit;
                };
                config.on_progress = [this](const AI::LlmProgress &info) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    model_status_ = modelLabel(info);
                    if (info.first_text_ms < 0) return;
                    last_text_ = Clock::now();
                    model_status_ += "  /  first text " + std::to_string(info.first_text_ms) + " ms  /  " +
                                     std::to_string(info.characters) + " chars";
                };
                config.allow_fallback_domains = false;
                if (!AI::LlmClient::httpSupported())
                    throw std::runtime_error("HTTP support is disabled. Rebuild Editor with libcurl or use Local templates.");
                if (!client->hasCredentials())
                    throw std::runtime_error("No model configured. Configure the Editor LLM or use Local templates.");
            }
            const char *action;
            switch (op)
            {
            case Op::Plan: case Op::AcceptDesign:
            case Op::Generate: case Op::Resume: case Op::LocalBackground: case Op::Approve: action = "generate"; break;
            case Op::Verify: action = "verify"; break;
            case Op::Apply: action = "apply"; break;
            case Op::Undo: action = "undo"; break;
            case Op::Redo: action = "redo"; break;
            case Op::Providers: action = "providers"; break;
            default: throw std::runtime_error("Unknown Studio operation.");
            }
            Json request = {{"op", action}, {"resume", resume}, {"approve_assets", approve},
                            {"review_design", plan}, {"accept_design", accept_design},
                            {"local_background", local_background},
                            {"image_provider", generate && external_art_ ? "external" : "procedural"},
                            {"visual_review", generate && visual_review_}, {"external_3d", generate && external_3d_},
                            {"assembly_review", generate && assembly_review_},
                            {"auto_rig", generate && auto_rig_}};
            if (plan && !create) request["keep_checks"] = keep_checks_;
            if (generate && ui_ != UI::Compatible)
                request["ui_policy"] = ui_ == UI::Components ? "components" : "preserve";
            if (!query)
                request.update({{"work", work_}, {"root", root}, {"new", create}, {"template", base},
                                {"prompt", prompt}, {"backend", backend_}, {"benchmark", benchmark},
                                {"player", GENESIS_STUDIO_PLAYER}});
            bool finished = false;
            int calls = 0, reviews = 0;
            auto receive = [&](const std::string &line) -> std::string {
                const auto msg = Json::parse(line);
                const std::string kind = msg.at("kind");
                if (finished) throw std::runtime_error("Unexpected worker response.");
                if (kind == "progress")
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    log_.push_back(msg.at("text").get<std::string>());
                    if (log_.size() > 80) log_.erase(log_.begin());
                }
                else if (kind == "model")
                {
                    if (quote_only) throw std::runtime_error("Unexpected model request during asset cost review.");
                    const bool assembly = msg.value("stage", "") == "Assembly review";
                    const bool review = assembly || msg.value("stage", "") == "Visual review";
                    const std::string png = msg.value("image_png", "");
                    if (!generate || cancelled_ || (review ? ++reviews > 2 : ++calls > 9))
                        return Json{{"error", "Generation stopped."}}.dump();
                    if (review != !png.empty() ||
                        (review && (!visual_review_ || assembly != assembly_review_ || plan ||
                                    png.size() > 1400000 || png.rfind("iVBORw0KGgo", 0) != 0 ||
                                    png.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=") != std::string::npos)))
                        return Json{{"error", "Unexpected or invalid Studio screenshot."}}.dump();
                    const auto system = msg.at("system").get<std::string>();
                    const auto user = msg.at("user").get<std::string>();
                    if (complete) return Json{{"text", complete(system, user)}}.dump();
                    const auto request_id = "request " + std::to_string(++model_calls_);
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        model_started_ = Clock::now();
                        last_text_ = {};
                        request_limit = std::min(worker_limit, model_started_ + std::chrono::seconds(client->config().timeout_seconds));
                        model_status_ = modelLabel({client->config().model});
                        log_.push_back(msg.value("stage", "Model") + "  /  " + request_id);
                    }
                    auto reply = client->complete({{"system", system}, {"user", user, png}});
                    if (reply.transport_failure == AI::TransportFailure::Cancelled && !cancelled_ &&
                        Clock::now() >= request_limit)
                        reply.transport_failure = AI::TransportFailure::ResponseTimeout;
                    const auto elapsed = std::to_string(static_cast<long>(reply.elapsed_ms)) + " ms";
                    std::string status;
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        model_started_ = {};
                        status = model_status_ + "  /  " + reply.wire_used;
                        log_.push_back(status + "  /  " + elapsed);
                    }
                    if (!reply.ok)
                        return Json{{"error", failureReason(reply) + " (" + request_id + ", " + elapsed +
                                              "). " + status + ". No files changed."},
                                    {"retryable", !cancelled_ && canRetry(reply)}}.dump();
                    return Json{{"text", reply.text}}.dump();
                }
                else if (kind == "ready")
                {
                    finished = true;
                    if (plan || msg.contains("design_review"))
                    {
                        if (!plan || msg.size() != 2 || !msg.contains("design_review"))
                            throw std::runtime_error("Expected a design review before generation. Check the Studio worker.");
                        result.design_review = reviewText(msg, "design_review");
                        return {};
                    }
                    if (query || msg.contains("providers"))
                    {
                        if (!query || msg.contains("approval")) throw std::runtime_error("Unexpected provider status.");
                        result.providers = reviewText(msg, "providers");
                        return {};
                    }
                    if (msg.contains("approval"))
                    {
                        if (!generate || !(external_art_ || external_3d_))
                            throw std::runtime_error("Unexpected asset quote.");
                        result.approval = reviewText(msg, "approval");
                        return {};
                    }
                    if (quote_only) throw std::runtime_error("Expected a new asset quote before continuing.");
                    result.summary = msg.value("summary", "");
                    result.diff = msg.value("diff", "");
                    result.test = msg.value("test", "");
                    result.quality = msg.value("quality", "");
                    result.criteria = msg.value("criteria", "");
                    result.assembly = msg.value("assembly", "");
                    result.files = msg.value("files", std::vector<std::string>{});
                    if (generate || op == Op::Verify)
                    {
                        const auto dir = fs::canonical(work_);
                        result.preview = (dir / "project/.studio/preview.png").string();
                        if (generate && assembly_review_)
                        {
                            if (fs::is_regular_file(dir / "comparison.png")) result.comparison = (dir / "comparison.png").string();
                            if (fs::is_regular_file(dir / "before.png")) result.before = (dir / "before.png").string();
                        }
                    }
                }
                else if (kind == "error")
                {
                    finished = true;
                    result.error = reviewText(msg, "text");
                    result.resumable = generate && msg.value("resumable", false);
                    result.asset_retry = result.resumable && msg.value("asset_retry", false);
                    result.can_local_background = result.asset_retry && msg.value("can_local_background", false);
                    result.check_original = result.asset_retry && msg.value("check_original", false);
                }
                else throw std::runtime_error("Unknown Studio worker response.");
                return {};
            };
            const char *python = std::getenv("GENESIS_STUDIO_PYTHON");
            std::string error;
            if (!runWorker({python && *python ? python : GENESIS_STUDIO_PYTHON, "-B", "-u", GENESIS_STUDIO_WORKER},
                           request.dump(), receive, cancelled_, error, timeout) || !finished)
            {
                result = {};
                result.error = error.empty() ? "Worker stopped. Check Python 3 and the Genesis tools." : error;
            }
        }
        catch (const std::exception &ex)
        {
            result = {};
            result.error = ex.what();
        }
        if (cancelled_)
        {
            result = {};
            result.error = query ? "Provider query cancelled." : "Draft cancelled. No changes applied.";
        }
        else if (query) result.model = configuredModel();
        else if (!result.design_review.empty()) next_ = {Op::AcceptDesign};
        else if (result.resumable) next_ = {Op::Resume, result.can_local_background, result.check_original};
        else if (!result.approval.empty()) next_ = {Op::Approve};
        else if (result.error.empty() && (generate || op == Op::Verify)) next_ = {Op::Apply};
        else if (result.error.empty()) next_ = {};
        return result;
    }

    Conversation conversation(const std::string &root)
    {
        Conversation out;
        const auto dir = fs::path(root) / ".studio";
        std::error_code ec;
        if (!fs::is_directory(fs::symlink_status(dir, ec))) return out;
        const auto pointer = dir / "undo.json";
        if (fs::is_regular_file(fs::symlink_status(pointer, ec)) && fs::file_size(pointer, ec) <= 1024 * 1024)
        {
            std::ifstream stream(pointer);
            const auto stacks = Json::parse(stream, nullptr, false);
            if (stacks.contains("token")) out.undo_count = 1; // Legacy single restore point.
            else if (stacks.contains("undo") && stacks["undo"].is_array() &&
                     stacks.contains("redo") && stacks["redo"].is_array())
            {
                out.undo_count = stacks["undo"].size();
                out.redo_count = stacks["redo"].size();
            }
        }
        const auto path = dir / "chat.json";
        if (!fs::is_regular_file(fs::symlink_status(path, ec)) || fs::file_size(path, ec) > 1024 * 1024) return out;
        std::ifstream f(path);
        auto history = Json::parse(f, nullptr, false);
        if (history.is_array())
            for (const auto &turn : history)
                if (turn.contains("prompt") && turn["prompt"].is_string() &&
                    turn.contains("summary") && turn["summary"].is_string())
                    out.turns.emplace_back(turn["prompt"].get<std::string>(), turn["summary"].get<std::string>());
        return out;
    }
}
