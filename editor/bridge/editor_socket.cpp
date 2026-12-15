#include "editor/bridge/editor_socket.hpp"

#if defined(__APPLE__) || defined(__linux__)
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace Genesis::Editor
{
    namespace
    {
        bool configure(int fd)
        {
            // Do not inherit the command channel when launching Studio workers.
            if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 || fcntl(fd, F_SETFL, O_NONBLOCK) < 0) return false;
#ifdef SO_NOSIGPIPE
            int on = 1;
            if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on)) != 0) return false;
#endif
            return true;
        }
    }

    bool EditorSocket::start(const std::string &path)
    {
        sockaddr_un addr{};
        struct stat st{};
        const std::filesystem::path p(path);
        if (!p.is_absolute() || path.size() >= sizeof(addr.sun_path) ||
            lstat(p.parent_path().c_str(), &st) || !S_ISDIR(st.st_mode) ||
            st.st_uid != geteuid() || (st.st_mode & 0077)) return false;
        addr.sun_family = AF_UNIX;
        std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
        server_ = socket(AF_UNIX, SOCK_STREAM, 0);
        if (server_ < 0 || !configure(server_) ||
            bind(server_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr))) return false;
        path_ = path;
        return listen(server_, 4) == 0;
    }

    void EditorSocket::disconnect()
    {
        if (client_ >= 0) close(client_);
        client_ = -1;
        input_.clear();
        output_.clear();
        sent_ = 0;
    }

    EditorSocket::~EditorSocket()
    {
        disconnect();
        if (server_ >= 0) close(server_);
        if (!path_.empty()) unlink(path_.c_str());
    }

    void EditorSocket::poll(const std::function<nlohmann::json(const nlohmann::json &)> &dispatch)
    {
        using Clock = std::chrono::steady_clock;
        using Json = nlohmann::json;
        if (client_ < 0)
        {
            client_ = accept(server_, nullptr, nullptr);
            if (client_ < 0) return;
            if (!configure(client_)) return disconnect();
            deadline_ = Clock::now() + std::chrono::seconds(5);
        }
        if (Clock::now() > deadline_) return disconnect();
        if (output_.empty())
        {
            char buf[16384];
            const auto n = recv(client_, buf, sizeof(buf), 0);
            if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
            if (n <= 0) return disconnect();
            input_.append(buf, size_t(n));
            if (input_.size() > 65536) return disconnect();
            if (input_.back() != '\n') return;
            // Drop abandoned requests (e.g. suspended Editor past the MCP timeout).
            if (recv(client_, buf, 1, MSG_PEEK) == 0) return disconnect();
            try
            {
                auto request = Json::parse(input_, [](int depth, Json::parse_event_t, Json &) {
                    if (depth > 8) throw std::invalid_argument("request too deep");
                    return true;
                });
                output_ = dispatch(request).dump() + "\n";
            }
            catch (const std::exception &)
            {
                output_ = "{\"ok\":false,\"error\":\"invalid_request\"}\n";
            }
        }
        int flags = 0;
#ifdef MSG_NOSIGNAL
        flags = MSG_NOSIGNAL;
#endif
        const auto n = send(client_, output_.data() + sent_, output_.size() - sent_, flags);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
        if (n <= 0) return disconnect();
        sent_ += size_t(n);
        if (sent_ == output_.size()) disconnect();
    }
}
#else
namespace Genesis::Editor
{
    EditorSocket::~EditorSocket() = default;
    bool EditorSocket::start(const std::string &) { return false; }
    void EditorSocket::poll(const std::function<nlohmann::json(const nlohmann::json &)> &) {}
}
#endif
