#pragma once

#include "json.hpp"
#include <chrono>
#include <functional>
#include <string>

namespace Genesis::Editor
{
    // Single outstanding local client. No worker ever accesses ECS or ImGui.
    class EditorSocket
    {
    public:
        EditorSocket() = default;
        EditorSocket(const EditorSocket &) = delete;
        EditorSocket &operator=(const EditorSocket &) = delete;
        ~EditorSocket();
        bool start(const std::string &path);
        void poll(const std::function<nlohmann::json(const nlohmann::json &)> &dispatch);

    private:
        void disconnect();
        int server_ = -1, client_ = -1;
        std::string path_, input_, output_;
        size_t sent_ = 0;
        std::chrono::steady_clock::time_point deadline_;
    };
}
