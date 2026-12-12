/*
 * Genesis Render - Pluggable External 3D Asset Provider Client
 *
 * Invokes a user-configured external 3D generation CLI declared in
 * `~/.config/genesis-render/providers.local.json` (or env `GENESIS_PROVIDERS_CONFIG`
 * / `GENESIS_3D_PROVIDER_CMD`) to synthesize validated 2K PBR GLB models without
 * hardcoding any proprietary endpoint or credentials in the engine repository.
 */
#ifndef __GENESIS_EXTERNAL_3D_PROVIDER_HPP__
#define __GENESIS_EXTERNAL_3D_PROVIDER_HPP__

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace Genesis
{
    namespace AI
    {
        struct External3DRequest
        {
            std::string prompt;
            std::string out_glb_path;
            std::string capability;
            int face_limit = 40000;
            int max_credits = 100;
            bool auto_rig = false;
        };

        struct External3DResult
        {
            bool ok = false;
            std::string glb_path;
            std::string provider_used;
            std::string task_id;
            int credits_quoted = 0;
            int quota_after = -1;
            int triangles = 0;
            size_t file_bytes = 0;
            std::string error;
        };

        class External3DProvider
        {
        public:
            using ProgressCallback = std::function<void(int progress_pct, const std::string &stage)>;

            static std::string defaultConfigPath();
            static bool isConfigured();
            static std::string configuredName();

            bool getQuota(int &available_out, std::string *error_out = nullptr);
            External3DResult generate3DModel(const External3DRequest &req, ProgressCallback progress_cb = nullptr);
        };
    } // namespace AI
} // namespace Genesis

#endif /* __GENESIS_EXTERNAL_3D_PROVIDER_HPP__ */
