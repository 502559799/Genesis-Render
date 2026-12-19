/*
 * Genesis Render - Pluggable External 3D Asset Provider Client implementation
 */
#include "ai/external_3d_provider.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "resource/resource_types.hpp"

#include "external/json.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <sstream>

#if defined(_WIN32)
#define GENESIS_POPEN _popen
#define GENESIS_PCLOSE _pclose
#else
#define GENESIS_POPEN popen
#define GENESIS_PCLOSE pclose
#endif

namespace Genesis
{
    namespace AI
    {
        using Json = nlohmann::json;

        namespace
        {
            struct ProviderSpec
            {
                bool valid = false;
                std::string name;
                std::vector<std::string> cmd;
                std::string default_capability;
                int default_face_limit = 40000;
                int default_max_credits = 100;
            };

            std::string expandHome(const std::string &p)
            {
                if (p.size() >= 2 && p[0] == '~' && (p[1] == '/' || p[1] == '\\'))
                {
                    const char *home = std::getenv("HOME");
                    if (!home || home[0] == '\0') home = std::getenv("USERPROFILE");
                    if (home && home[0] != '\0') return std::string(home) + p.substr(1);
                }
                return p;
            }

            std::string shellQuote(const std::string &arg)
            {
#if defined(_WIN32)
                std::string out = "\"";
                for (char c : arg)
                {
                    if (c == '"') out += "\\\"";
                    else out.push_back(c);
                }
                out += "\"";
                return out;
#else
                std::string out = "'";
                for (char c : arg)
                {
                    if (c == '\'') out += "'\\''";
                    else out.push_back(c);
                }
                out += "'";
                return out;
#endif
            }

            std::string buildCommandLine(const std::vector<std::string> &argv)
            {
                std::string line;
                for (size_t i = 0; i < argv.size(); ++i)
                {
                    if (i > 0) line.push_back(' ');
                    line += shellQuote(argv[i]);
                }
                return line;
            }

            ProviderSpec loadProviderSpec()
            {
                ProviderSpec spec;
                if (const char *env_cmd = std::getenv("GENESIS_3D_PROVIDER_CMD"); env_cmd && env_cmd[0] != '\0')
                {
                    std::istringstream iss(env_cmd);
                    std::string tok;
                    while (iss >> tok) spec.cmd.push_back(expandHome(tok));
                    if (!spec.cmd.empty())
                    {
                        spec.valid = true;
                        spec.name = "Env 3D Provider";
                        return spec;
                    }
                }

                const std::string cfg_path = External3DProvider::defaultConfigPath();
                if (cfg_path.empty() || !ResourceIO::fileExists(cfg_path)) return spec;
                std::string text;
                if (!ResourceIO::readFileText(cfg_path, text) || text.empty()) return spec;
                try
                {
                    Json doc = Json::parse(text);
                    if (doc.contains("3d") && doc["3d"].is_object())
                    {
                        const Json &d = doc["3d"];
                        spec.name = d.value("name", "External 3D Provider");
                        spec.default_capability = d.value("capability", "");
                        spec.default_face_limit = d.value("face_limit", 40000);
                        spec.default_max_credits = d.value("max_credits", 100);
                        if (d.contains("cmd") && d["cmd"].is_array())
                        {
                            for (const Json &c : d["cmd"])
                            {
                                if (c.is_string() && !c.get<std::string>().empty())
                                    spec.cmd.push_back(expandHome(c.get<std::string>()));
                            }
                        }
                        spec.valid = !spec.cmd.empty();
                    }
                }
                catch (...)
                {
                }
                return spec;
            }

            uint32_t readU32LE(const uint8_t *p)
            {
                return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
            }

            bool validateGlbFile(const std::string &path, int &triangles_out, size_t &bytes_out, std::string &err_out)
            {
                triangles_out = 0;
                bytes_out = 0;
                std::string bytes;
                if (!ResourceIO::readFileText(path, bytes) || bytes.size() < 20)
                {
                    err_out = "Missing or invalid GLB file: " + path;
                    return false;
                }
                bytes_out = bytes.size();
                const uint8_t *raw = reinterpret_cast<const uint8_t *>(bytes.data());
                if (readU32LE(raw) != 0x46546C67u)
                {
                    err_out = "Invalid GLB magic header";
                    return false;
                }
                const uint32_t json_len = readU32LE(raw + 12);
                if (20u + json_len > bytes.size())
                {
                    err_out = "Truncated GLB JSON chunk";
                    return false;
                }
                try
                {
                    Json doc = Json::parse(bytes.substr(20, json_len));
                    const Json &accessors = doc.contains("accessors") ? doc["accessors"] : Json::array();
                    if (doc.contains("meshes") && doc["meshes"].is_array())
                    {
                        for (const Json &mesh : doc["meshes"])
                        {
                            if (!mesh.contains("primitives") || !mesh["primitives"].is_array()) continue;
                            for (const Json &prim : mesh["primitives"])
                            {
                                if (prim.value("mode", 4) != 4) continue;
                                if (prim.contains("indices") && prim["indices"].is_number_integer())
                                {
                                    const size_t idx = prim["indices"].get<size_t>();
                                    if (idx < accessors.size())
                                        triangles_out += accessors[idx].value("count", 0) / 3;
                                }
                            }
                        }
                    }
                }
                catch (const std::exception &ex)
                {
                    err_out = std::string("GLB JSON parse error: ") + ex.what();
                    return false;
                }
                return triangles_out > 0;
            }

            std::string extractLastJsonObject(const std::string &text)
            {
                size_t end = text.rfind('}');
                if (end == std::string::npos) return {};
                int depth = 0;
                bool in_str = false;
                for (size_t i = end + 1; i-- > 0;)
                {
                    const char c = text[i];
                    if (c == '"' && (i == 0 || text[i - 1] != '\\')) in_str = !in_str;
                    if (in_str) continue;
                    if (c == '}') ++depth;
                    else if (c == '{')
                    {
                        --depth;
                        if (depth == 0) return text.substr(i, end - i + 1);
                    }
                }
                return {};
            }
        } // namespace

        std::string External3DProvider::defaultConfigPath()
        {
            if (const char *ov = std::getenv("GENESIS_PROVIDERS_CONFIG"); ov && ov[0] != '\0')
                return expandHome(ov);
            const char *home = std::getenv("HOME");
            if (!home || home[0] == '\0') home = std::getenv("USERPROFILE");
            if (!home || home[0] == '\0') return {};
            return std::string(home) + "/.config/genesis-render/providers.local.json";
        }

        bool External3DProvider::isConfigured()
        {
            return loadProviderSpec().valid;
        }

        std::string External3DProvider::configuredName()
        {
            const ProviderSpec s = loadProviderSpec();
            return s.valid ? s.name : std::string();
        }

        bool External3DProvider::getQuota(int &available_out, std::string *error_out)
        {
            available_out = -1;
#if defined(__EMSCRIPTEN__) || defined(GENESIS_MOBILE)
            if (error_out) *error_out = "External CLI providers unavailable on this platform";
            return false;
#else
            const ProviderSpec spec = loadProviderSpec();
            if (!spec.valid)
            {
                if (error_out) *error_out = "No external 3D provider configured in " + defaultConfigPath();
                return false;
            }
            std::vector<std::string> argv = spec.cmd;
            argv.push_back("quota");
            const std::string cmdline = buildCommandLine(argv) + " 2>&1";
            FILE *fp = GENESIS_POPEN(cmdline.c_str(), "r");
            if (!fp)
            {
                if (error_out) *error_out = "Failed to spawn external 3D provider";
                return false;
            }
            std::string output;
            char buf[512];
            while (std::fgets(buf, sizeof(buf), fp)) output += buf;
            const int rc = GENESIS_PCLOSE(fp);
            const std::string jstr = extractLastJsonObject(output);
            if (rc != 0 || jstr.empty())
            {
                if (error_out) *error_out = output.empty() ? "Provider quota check failed" : output.substr(0, 220);
                return false;
            }
            try
            {
                Json j = Json::parse(jstr);
                available_out = j.value("available", -1);
                return available_out >= 0;
            }
            catch (const std::exception &ex)
            {
                if (error_out) *error_out = ex.what();
                return false;
            }
#endif
        }

        External3DResult External3DProvider::generate3DModel(const External3DRequest &req, ProgressCallback progress_cb)
        {
            External3DResult out;
#if defined(__EMSCRIPTEN__) || defined(GENESIS_MOBILE)
            out.error = "External CLI providers unavailable on this platform";
            return out;
#else
            const ProviderSpec spec = loadProviderSpec();
            if (!spec.valid)
            {
                out.error = "No external 3D provider configured (~/.config/genesis-render/providers.local.json)";
                return out;
            }
            if (req.prompt.empty() || req.out_glb_path.empty())
            {
                out.error = "prompt and out_glb_path are required";
                return out;
            }
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::path(req.out_glb_path).parent_path(), ec);

            std::vector<std::string> argv = spec.cmd;
            argv.push_back("gen-3d");
            argv.push_back("--prompt");
            argv.push_back(req.prompt);
            argv.push_back("--out");
            argv.push_back(req.out_glb_path);
            argv.push_back("--face-limit");
            argv.push_back(std::to_string(req.face_limit > 0 ? req.face_limit : spec.default_face_limit));
            argv.push_back("--max-credits");
            argv.push_back(std::to_string(req.max_credits > 0 ? req.max_credits : spec.default_max_credits));
            const std::string cap = !req.capability.empty() ? req.capability : spec.default_capability;
            if (!cap.empty())
            {
                argv.push_back("--capability");
                argv.push_back(cap);
            }
            if (req.auto_rig)
            {
                argv.push_back("--rig");
            }

            if (progress_cb) progress_cb(0, "Starting external 3D asset provider (" + spec.name + ")...");
            const std::string cmdline = buildCommandLine(argv) + " 2>&1";
            FILE *fp = GENESIS_POPEN(cmdline.c_str(), "r");
            if (!fp)
            {
                out.error = "Failed to spawn external 3D provider CLI";
                return out;
            }

            std::string all_output;
            char line_buf[1024];
            while (std::fgets(line_buf, sizeof(line_buf), fp))
            {
                std::string line(line_buf);
                all_output += line;
                if (line.rfind("[progress]", 0) == 0 && progress_cb)
                {
                    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
                    std::istringstream iss(line.substr(10));
                    int pct = 0;
                    iss >> pct;
                    std::string stage;
                    std::getline(iss, stage);
                    while (!stage.empty() && stage.front() == ' ') stage.erase(stage.begin());
                    progress_cb(pct, stage.empty() ? ("Generating 3D model (" + std::to_string(pct) + "%)...") : stage);
                }
            }
            const int rc = GENESIS_PCLOSE(fp);
            if (rc != 0)
            {
                out.error = all_output.empty() ? "External 3D provider failed" : all_output.substr(0, 280);
                return out;
            }

            const std::string jstr = extractLastJsonObject(all_output);
            if (!jstr.empty())
            {
                try
                {
                    Json j = Json::parse(jstr);
                    out.provider_used = j.value("provider", spec.name);
                    out.task_id = j.value("task_id", "");
                    out.credits_quoted = j.value("credits_quoted", 0);
                    out.quota_after = j.value("quota_after", -1);
                }
                catch (...)
                {
                }
            }
            if (out.provider_used.empty()) out.provider_used = spec.name;

            std::string verr;
            if (!validateGlbFile(req.out_glb_path, out.triangles, out.file_bytes, verr))
            {
                out.error = verr;
                return out;
            }

            out.glb_path = req.out_glb_path;
            out.ok = true;
            GEN_LOG_INFO("[External3D] Generated GLB -> %s (%zu bytes, %d tris, provider=%s)",
                         out.glb_path.c_str(), out.file_bytes, out.triangles, out.provider_used.c_str());
            return out;
#endif
        }
    } // namespace AI
} // namespace Genesis
