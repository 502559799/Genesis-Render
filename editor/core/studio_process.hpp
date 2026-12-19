#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <string>
#include <vector>

namespace Genesis::Editor::Studio
{
    inline constexpr auto workerTimeout = std::chrono::minutes(8);
    // Allow 4 x 600s images and 3 x 1650s rigged models in sequence, plus text and playtesting.
    inline constexpr auto approvedAssetTimeout = std::chrono::minutes(150);

    // Call from a background thread. Only trusted launch arguments belong in argv;
    // prompts and replies travel over stdin. An empty callback result sends nothing.
    // Cancellation stops the process group even during on_line, but runWorker must
    // wait for the synchronous callback to return before releasing its captures.
    bool runWorker(const std::vector<std::string> &argv, const std::string &first_line,
                   const std::function<std::string(const std::string &)> &on_line,
                   const std::atomic_bool &cancel, std::string &error,
                   std::chrono::minutes timeout = workerTimeout);

    // One-shot CLI, not the agent's line protocol. Drain both streams, retaining
    // the JSON document and (only on failure) the tail of the toolchain log.
    bool runMobileCli(const std::vector<std::string> &argv, const std::atomic_bool &cancel,
                      std::string &output, std::string &error);
}
