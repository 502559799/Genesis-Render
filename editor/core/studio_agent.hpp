#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace Genesis::Editor::Studio
{
    // One task owns the staged project from generation through review. Discarding it
    // destroys the private copy, never the source project.
    class AgentTask
    {
    public:
        enum class Op { Generate, Verify, Apply, Undo, Redo, Resume, Approve, Providers, LocalBackground, Plan, AcceptDesign };
        enum class UI { Compatible, Preserve, Components };
        struct Result
        {
            std::string error, summary, diff, test, preview, quality;
            std::string comparison, before;
            std::string design_review, criteria, assembly, approval, providers, model;
            std::vector<std::string> files;
            bool resumable = false, asset_retry = false;
            bool can_local_background = false, check_original = false;
        };
        using Complete = std::function<std::string(const std::string &, const std::string &)>;

        AgentTask(std::string project, bool create, std::string backend,
                  bool external_art = false, bool visual_review = false,
                  bool external_3d = false, bool auto_rig = false, bool keep_checks = true,
                  bool assembly_review = false, UI ui = UI::Compatible);
        ~AgentTask();
        Result run(Op op, const std::string &prompt = {}, const std::string &base = {},
                   bool benchmark = false, const Complete &complete = {});
        void cancel() { cancelled_ = true; }
        std::vector<std::string> progress() const;
        const std::string root;
        const bool create;

    private:
        std::string work_, backend_;
        const bool external_art_, visual_review_, external_3d_, auto_rig_, keep_checks_, assembly_review_;
        const UI ui_;
        // A retry offers one choice of continuation. Only a fresh quote enables Approve.
        struct Pending
        {
            std::optional<Op> op;
            bool can_local_background = false, check_original = false;
        } next_;
        std::atomic_bool cancelled_{false};
        mutable std::mutex mutex_;
        std::vector<std::string> log_;
        std::chrono::steady_clock::time_point model_started_{}, last_text_{};
        std::string model_status_;
        unsigned model_calls_ = 0;
    };

    struct Conversation
    {
        std::vector<std::pair<std::string, std::string>> turns;
        size_t undo_count = 0, redo_count = 0;
    };
    Conversation conversation(const std::string &root);
}
