#include "editor/core/studio_process.hpp"

#if defined(__APPLE__) || defined(__linux__)
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <string_view>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#endif

namespace Genesis::Editor::Studio
{
#if defined(__APPLE__) || defined(__linux__)
    namespace
    {
        using Clock = std::chrono::steady_clock;
        constexpr size_t maxLine = 2 * 1024 * 1024;
        constexpr const char *cancelled = "Studio worker cancelled.";
        constexpr char timedOut[] = "Studio reached the task limit.";

        // Independent streams let Python close stdin or stdout separately. Socket
        // writes suppress SIGPIPE locally without changing the editor's handlers.
        struct Channel
        {
            int fd[2]{-1, -1};

            ~Channel()
            {
                for (int end : fd) if (end >= 0) close(end);
            }

            bool openPair()
            {
                int type = SOCK_STREAM;
#ifdef SOCK_CLOEXEC
                type |= SOCK_CLOEXEC;
#endif
                if (socketpair(AF_UNIX, type, 0, fd) != 0) return false;
                for (int &end : fd)
                {
                    // An editor launched without a console may have closed 0/1/2.
                    if (end <= STDERR_FILENO)
                    {
                        int moved = fcntl(end, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
                        if (moved < 0) return false;
                        close(end);
                        end = moved;
                    }
#ifndef SOCK_CLOEXEC
                    if (fcntl(end, F_SETFD, FD_CLOEXEC) < 0) return false;
#endif
                }
#ifdef __APPLE__
                int enabled = 1;
                if (setsockopt(fd[0], SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)) != 0)
                    return false;
#endif
                return true;
            }

            void closeChildEnd()
            {
                close(fd[1]);
                fd[1] = -1;
            }
        };

        bool launch(const std::vector<std::string> &argv, Channel &input, Channel &output, pid_t &pid,
                    Channel *mobileLog = nullptr)
        {
            std::vector<char *> args;
            for (const auto &arg : argv) args.push_back(const_cast<char *>(arg.c_str()));
            args.push_back(nullptr);

            // The editor handles model requests. Do not forward API keys or Python
            // startup hooks to the worker and any player it starts.
            std::vector<std::string> env{"PYTHONIOENCODING=utf-8"};
            for (auto name : {"PATH", "HOME", "USER", "LOGNAME", "TMPDIR", "LANG", "LC_ALL", "LC_CTYPE",
                              "DISPLAY", "WAYLAND_DISPLAY", "XAUTHORITY", "XDG_RUNTIME_DIR", "GENESIS_FONT_FALLBACK"})
                if (auto value = std::getenv(name)) env.emplace_back(std::string(name) + "=" + value);
            if (mobileLog)
                for (auto name : {"GENESIS_SDL_SOURCE", "ANDROID_HOME", "ANDROID_SDK_ROOT", "ANDROID_NDK_HOME",
                                  "JAVA_HOME", "DEVELOPER_DIR", "CMAKE_BUILD_PARALLEL_LEVEL"})
                    if (auto value = std::getenv(name)) env.emplace_back(std::string(name) + "=" + value);
            // Only the explicitly confirmed AAB command may inherit upload-key passwords.
            if (mobileLog && argv.size() > 8 && argv[3] == "export-mobile" && argv[5] == "--platform" &&
                argv[6] == "android" && argv[7] == "--format" && argv[8] == "aab")
                for (auto name : {"GENESIS_ANDROID_STORE_PASSWORD", "GENESIS_ANDROID_KEY_PASSWORD"})
                    if (auto value = std::getenv(name)) env.emplace_back(std::string(name) + "=" + value);
            std::vector<char *> envp;
            for (auto &entry : env) envp.push_back(entry.data());
            envp.push_back(nullptr);

            posix_spawnattr_t attr;
            if (posix_spawnattr_init(&attr) != 0) return false;
            posix_spawn_file_actions_t actions;
            if (posix_spawn_file_actions_init(&actions) != 0)
            {
                posix_spawnattr_destroy(&attr);
                return false;
            }
            short flags = POSIX_SPAWN_SETPGROUP;
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
            flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
            bool ready = posix_spawnattr_setflags(&attr, flags) == 0 &&
                         posix_spawnattr_setpgroup(&attr, 0) == 0 &&
                         posix_spawn_file_actions_adddup2(&actions, input.fd[1], STDIN_FILENO) == 0 &&
                         posix_spawn_file_actions_adddup2(&actions, output.fd[1], STDOUT_FILENO) == 0 &&
                         (mobileLog ? posix_spawn_file_actions_adddup2(&actions, mobileLog->fd[1], STDERR_FILENO) :
                                      posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0)) == 0;
#if defined(__GLIBC__) && defined(__USE_GNU)
#if __GLIBC_PREREQ(2, 34)
            ready = ready && posix_spawn_file_actions_addclosefrom_np(&actions, STDERR_FILENO + 1) == 0;
#endif
#endif
            pid_t child;
            bool started = ready && posix_spawnp(&child, args[0], &actions, &attr, args.data(), envp.data()) == 0;
            posix_spawn_file_actions_destroy(&actions);
            posix_spawnattr_destroy(&attr);
            if (!started) return false;
            pid = child;
            input.closeChildEnd();
            output.closeChildEnd();
            if (mobileLog) mobileLog->closeChildEnd();
            return true;
        }

        struct Worker
        {
            pid_t pid = -1;
            int status = 0;
            const char *failure = nullptr;
            std::atomic_bool stop{false};
            std::thread monitor;

            void reap()
            {
                // Keep the leader waitable until the whole group has been signalled:
                // its PID cannot be reused for an unrelated process group meanwhile.
                kill(-pid, SIGKILL);
                pid_t result;
                do { result = waitpid(pid, &status, 0); } while (result < 0 && errno == EINTR);
                if (result < 0) failure = "Cannot collect Studio worker status.";
                pid = -1;
            }

            ~Worker()
            {
                stop = true;
                if (monitor.joinable()) monitor.join();
                if (pid > 0) reap(); // Also covers failure to start the monitor.
            }

            void checkExit()
            {
                siginfo_t info{};
                if (waitid(P_PID, pid, &info, WEXITED | WNOHANG | WNOWAIT) == 0)
                {
                    if (info.si_pid == pid) reap();
                }
                else if (errno != EINTR)
                {
                    if (errno == ECHILD) pid = -1;
                    failure = "Cannot wait for Studio worker.";
                }
            }

            // This is the only waiter. It remains responsive while on_line is
            // blocked in a model call or the worker isn't reading its stdin.
            void watch(const std::atomic_bool &cancel, Clock::time_point deadline, int input, int output)
            {
                while (!stop && !cancel && Clock::now() < deadline)
                {
                    checkExit();
                    if (failure) break;
                    if (pid < 0) return; // Leave buffered stdout available to the reader.
                    std::this_thread::sleep_for(std::chrono::milliseconds(25));
                }
                if (cancel) failure = cancelled;
                else if (Clock::now() >= deadline) failure = timedOut;
                shutdown(input, SHUT_RDWR);
                shutdown(output, SHUT_RDWR);
                if (pid > 0) reap();
            }
        };

        bool validLine(const std::string &line)
        {
            return line.size() <= maxLine && line.find_first_of("\r\n") == std::string::npos;
        }

        bool writeLine(int fd, const std::string &line)
        {
            if (!validLine(line)) return false;
            const std::string data = line + '\n';
            size_t sent = 0;
            while (sent < data.size())
            {
#ifdef __APPLE__
                constexpr int flags = 0; // SO_NOSIGPIPE on this endpoint.
#else
                constexpr int flags = MSG_NOSIGNAL;
#endif
                ssize_t n = send(fd, data.data() + sent, data.size() - sent, flags);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) return false;
                sent += size_t(n);
            }
            return true;
        }

        const char *exchangeLines(int input, int output, const std::string &first,
                                  const std::function<std::string(const std::string &)> &onLine,
                                  const std::atomic_bool &cancel, Clock::time_point deadline)
        {
            if (!writeLine(input, first)) return "Cannot write Studio worker request.";
            std::string line;
            char buffer[16384];
            for (;;)
            {
                if (cancel) return cancelled;
                if (Clock::now() >= deadline) return timedOut;
                ssize_t n = read(output, buffer, sizeof(buffer));
                if (n < 0 && errno == EINTR) continue;
                if (n < 0) return "Cannot read Studio worker output.";
                if (n == 0 && line.empty()) return nullptr;
                std::string_view chunk(buffer, size_t(n));
                do
                {
                    auto end = chunk.find('\n');
                    line.append(chunk.substr(0, end));
                    if (line.size() > maxLine && !(line.size() == maxLine + 1 && line.back() == '\r'))
                        return "Studio worker output exceeds 2 MiB per line.";
                    if (end == std::string_view::npos && n != 0) break;
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (cancel) return cancelled;
                    if (Clock::now() >= deadline) return timedOut;
                    const auto reply = onLine(line);
                    if (cancel) return cancelled;
                    if (Clock::now() >= deadline) return timedOut;
                    if (!reply.empty() && !writeLine(input, reply)) return "Cannot write Studio worker reply.";
                    line.clear();
                    if (n == 0) return nullptr;
                    chunk.remove_prefix(end + 1);
                } while (!chunk.empty());
            }
        }
    }
#endif

    bool runExportCli(const std::vector<std::string> &argv, const std::atomic_bool &cancel,
                      std::string &output, std::string &error)
    {
        output.clear();
        error.clear();
#if defined(__APPLE__) || defined(__linux__)
        if (cancel) error = "Export cancelled.";
        else if (argv.empty() || argv[0].empty() || (argv[0] != "python3" && argv[0][0] != '/'))
            error = "Invalid Python executable.";
        for (const auto &arg : argv)
            if (arg.find('\0') != std::string::npos) error = "Invalid export argument.";
        if (!error.empty()) return false;

        Channel input, result, log;
        Worker worker;
        if (!input.openPair() || !result.openPair() || !log.openPair() ||
            !launch(argv, input, result, worker.pid, &log))
        {
            error = "Cannot start export. Check the Python 3 installation.";
            return false;
        }
        shutdown(input.fd[0], SHUT_WR);
        pollfd streams[] = {{result.fd[0], POLLIN, 0}, {log.fd[0], POLLIN, 0}};
        std::string tail;
        constexpr size_t logLimit = 8192;
        // A build may produce megabytes of diagnostics before its first byte
        // of JSON. Never wait on just one socket, even during cancellation.
        while (worker.pid > 0 || streams[0].fd >= 0 || streams[1].fd >= 0)
        {
            if (cancel) { error = "Export cancelled."; return false; }
            if (worker.pid > 0) worker.checkExit();
            if (worker.failure) { error = worker.failure; return false; }
            const int ready = poll(streams, 2, worker.pid > 0 ? 25 : 0);
            if (ready < 0 && errno == EINTR) continue;
            if (ready < 0) { error = "Cannot poll export output."; return false; }
            if (!ready && worker.pid < 0) break;
            for (auto &stream : streams)
            {
                if (!stream.revents) continue;
                char buf[16384];
                const auto n = read(stream.fd, buf, sizeof(buf));
                if (n < 0 && errno == EINTR) continue;
                if (n < 0) { error = "Cannot read export output."; return false; }
                if (!n) { stream.fd = -1; continue; }
                if (stream.fd == result.fd[0])
                {
                    output.append(buf, size_t(n));
                    if (output.size() > maxLine) { error = "Export JSON exceeds 2 MiB."; return false; }
                }
                else
                {
                    tail.append(buf, size_t(n));
                    if (tail.size() > logLimit) tail.erase(0, tail.size() - logLimit);
                }
            }
        }
        if (!WIFEXITED(worker.status)) error = "Export terminated abnormally.";
        else if (WEXITSTATUS(worker.status))
            error = "Export failed (exit " + std::to_string(WEXITSTATUS(worker.status)) + ").";
        if (!error.empty() && !tail.empty()) error += "\n" + tail;
#else
        (void)argv;
        (void)cancel;
        error = "Export is available only on macOS and Linux.";
#endif
        return error.empty();
    }

    bool runWorker(const std::vector<std::string> &argv, const std::string &first_line,
                   const std::function<std::string(const std::string &)> &on_line,
                   const std::atomic_bool &cancel, std::string &error, std::chrono::minutes timeout)
    {
#if defined(__APPLE__) || defined(__linux__)
        error.clear();
        if (cancel) error = cancelled;
        else if (argv.empty() || argv[0].empty() || (argv[0] != "python3" && argv[0][0] != '/') || !on_line)
            error = "Invalid Studio worker arguments.";
        else if (!validLine(first_line)) error = "Expected one Studio worker request of at most 2 MiB.";
        for (const auto &arg : argv)
            if (arg.find('\0') != std::string::npos) error = "Invalid Studio worker argument.";
        if (!error.empty()) return false;

        try
        {
            const auto deadline = Clock::now() + timeout;
            Channel input, output;
            Worker worker;
            if (!input.openPair() || !output.openPair() || !launch(argv, input, output, worker.pid))
            {
                error = "Cannot start Studio worker. Check the Python 3 installation.";
                return false;
            }
            worker.monitor = std::thread(&Worker::watch, &worker, std::cref(cancel), deadline, input.fd[0], output.fd[0]);
            const char *problem = exchangeLines(input.fd[0], output.fd[0], first_line, on_line, cancel, deadline);
            if (problem) worker.stop = true;
            shutdown(input.fd[0], SHUT_WR);
            worker.monitor.join();
            if (worker.failure) problem = worker.failure;
            if (problem == timedOut)
                error = "Studio reached the " + std::to_string(timeout.count()) + "-minute task limit.";
            else if (problem) error = problem;
            else if (!WIFEXITED(worker.status)) error = "Studio worker terminated abnormally.";
            else if (WEXITSTATUS(worker.status) != 0)
                error = "Studio worker exited with code " + std::to_string(WEXITSTATUS(worker.status)) + ".";
        }
        catch (...)
        {
            // Callback exceptions can contain credentials, prompts or raw model responses.
            error = "Studio worker communication or callback failed.";
        }
        return error.empty();
#else
        (void)argv;
        (void)first_line;
        (void)on_line;
        (void)cancel;
        (void)timeout;
        error = "Studio Python workers are currently available only on macOS and Linux.";
        return false;
#endif
    }
}
