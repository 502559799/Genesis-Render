#include "game/multiplayer.hpp"
#include "ecs/components.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

#if !defined(__EMSCRIPTEN__) && !defined(GENESIS_MOBILE) && (defined(__APPLE__) || defined(__linux__))
#define GENESIS_DESKTOP_UDP 1
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#else
#define GENESIS_DESKTOP_UDP 0
#endif

namespace Genesis::Net
{
#if GENESIS_DESKTOP_UDP
    namespace
    {
        using namespace std::chrono_literals;
        using Sync = ECS::MultiplayerSyncComponent;
        using Transform = ECS::TransformComponent;
        constexpr auto timeout = 3s;
        constexpr uint32_t version = 0x47530101;
        enum Kind : uint32_t { Hello = 1, Welcome, Controls, Snapshot, Leave };
        constexpr size_t header = 6, record = 9; // All fields are network-order 32-bit words.
        constexpr size_t capacity = header + record * Session::max_objects;
        static_assert(capacity * 4 <= 1200 && sizeof(float) == 4 && sizeof(int) == 4);
        struct Packet
        {
            // Extra word lets recvfrom detect a truncated oversized datagram.
            // Only sent fields and validated receive lengths are read.
            std::array<uint32_t, capacity + 1> words;
            void put(size_t i, uint32_t v) { words[i] = htonl(v); }
            uint32_t get(size_t i) const { return ntohl(words[i]); }
            template<typename T> void bits(size_t i, T v)
            {
                static_assert(sizeof(T) == 4);
                uint32_t n;
                std::memcpy(&n, &v, 4);
                put(i, n);
            }
            template<typename T> T read(size_t i) const
            {
                static_assert(sizeof(T) == 4);
                const auto n = get(i);
                T v;
                std::memcpy(&v, &n, 4);
                return v;
            }
        };

        struct Pose
        {
            Math::Vec3 pos;
            Math::Quat rot;
            int state = 0;
            bool valid() const
            {
                const float len = rot.lengthSquared();
                return std::isfinite(Math::lengthSquared(pos)) && Math::lengthSquared(pos) <= 1e14f &&
                       len > 0.99f && len < 1.01f;
            }
        };
        struct Binding
        {
            ECS::Entity entity;
            int id;
            std::string name;
            Pose target;
        };

        uint32_t newEpoch()
        {
            // Session generation for rejecting delayed datagrams, not authentication.
            const auto n = Session::Clock::now().time_since_epoch().count();
            return uint32_t(n ^ (n >> 32)) | 1u;
        }

        bool sameAddress(const sockaddr_in &a, const sockaddr_in &b)
        {
            return a.sin_port == b.sin_port && a.sin_addr.s_addr == b.sin_addr.s_addr;
        }
    }

    struct Session::Impl
    {
        int fd = -1;
        sockaddr_in peer{};
        uint32_t epoch = newEpoch(), peer_epoch = 0, tx = 0, rx = 0, layout = 2166136261u;
        uint64_t revision = 0;
        Clock::time_point last{}, next{};
        Input input{};
        std::vector<Binding> links;

        ~Impl() { if (fd >= 0) ::close(fd); }

        bool valid(ECS::World &w) const
        {
            if (revision != w.clearRevision() || w.pool<Sync>()->entities().size() != links.size()) return false;
            for (const auto &l : links)
            {
                const auto *s = w.getComponent<Sync>(l.entity);
                if (!s || s->network_id != l.id || !w.hasComponent<Transform>(l.entity) ||
                    w.entityName(l.entity) != l.name) return false;
            }
            return true;
        }

        void forget(Status &s)
        {
            if (s.role == Role::Host) peer = {};
            epoch = newEpoch();
            peer_epoch = tx = rx = 0;
            next = {};
            input = {};
            s.connected = false;
            s.age_ms = 0;
        }

        // No partial writes. Validate the complete object set before replacing any target.
        bool accept(const Packet &p, size_t bytes, sockaddr_in from, Status &s, Clock::time_point now)
        {
            if (bytes < header * 4 || bytes > capacity * 4 || p.get(0) != version) return false;
            const bool host = s.role == Role::Host;
            if ((!host || peer_epoch) && !sameAddress(from, peer)) return false;
            if (p.get(1) != layout)
            {
                if (!s.connected) s.message = "Scene mismatch (check sync IDs and names)";
                return false;
            }
            const auto kind = p.get(2), src = p.get(3), dest = p.get(4), seq = p.get(5);
            if (!src || !seq || (peer_epoch && src != peer_epoch) || (rx && (seq - rx == 0 || seq - rx >= 0x80000000u)))
                return false;
            if (kind == Hello && host && !s.connected && !dest && bytes == header * 4)
            {
                peer = from;
                peer_epoch = src;
                next = {};
            }
            else if (dest != epoch) return false;
            else if (kind == Welcome && !host && !s.connected && bytes == header * 4)
            {
                peer_epoch = src;
                next = {};
            }
            else if (!peer_epoch) return false;
            else if (kind == Leave && bytes == header * 4)
            {
                forget(s);
                s.message = "Peer left";
                return true;
            }
            else if (kind == Controls && host && bytes == (header + 3) * 4)
            {
                const float x = p.read<float>(header), y = p.read<float>(header + 1);
                if (!(std::abs(x) <= 1.f && std::abs(y) <= 1.f) || p.get(header + 2) > 65535) return false;
                input = {x, y, uint16_t(p.get(header + 2))};
                if (!s.connected) next = {};
                s.connected = true;
            }
            else if (kind == Snapshot && !host && bytes == (header + record * links.size()) * 4)
            {
                std::array<Pose, Session::max_objects> poses;
                for (size_t i = 0; i < links.size(); ++i)
                {
                    const size_t j = header + i * record;
                    if (p.get(j) != uint32_t(links[i].id)) return false;
                    auto &v = poses[i];
                    v.pos = {p.read<float>(j+1), p.read<float>(j+2), p.read<float>(j+3)};
                    v.rot = {p.read<float>(j+4), p.read<float>(j+5), p.read<float>(j+6), p.read<float>(j+7)};
                    v.state = p.read<int>(j+8);
                    if (!v.valid()) return false;
                }
                for (size_t i = 0; i < links.size(); ++i) links[i].target = poses[i];
                s.connected = true;
            }
            else return false;
            rx = seq;
            last = now;
            s.message.clear();
            ++s.received;
            return true;
        }

        void transmit(Kind kind, Status &s, ECS::World *w = nullptr)
        {
            Packet p;
            if (++tx == 0) ++tx;
            p.put(0, version);
            p.put(1, layout);
            p.put(2, kind);
            p.put(3, epoch);
            p.put(4, peer_epoch);
            p.put(5, tx);
            size_t end = header;
            if (kind == Controls)
            {
                p.bits(end++, input.x);
                p.bits(end++, input.y);
                p.put(end++, input.buttons);
            }
            else if (kind == Snapshot)
            {
                for (const auto &l : links)
                {
                    const auto &t = *w->getComponent<Transform>(l.entity);
                    const Pose v{t.position, t.rotation.normalized(), w->getComponent<Sync>(l.entity)->state};
                    if (!v.valid()) { s.message = "Invalid host transform"; return; }
                    p.put(end++, uint32_t(l.id));
                    p.bits(end++, v.pos.x); p.bits(end++, v.pos.y); p.bits(end++, v.pos.z);
                    p.bits(end++, v.rot.x); p.bits(end++, v.rot.y); p.bits(end++, v.rot.z); p.bits(end++, v.rot.w);
                    p.bits(end++, v.state);
                }
            }
            if (::sendto(fd, p.words.data(), end * 4, 0, reinterpret_cast<const sockaddr *>(&peer), sizeof(peer)) < 0)
            {
                if (errno != EAGAIN && errno != EWOULDBLOCK) s.message = std::strerror(errno);
            }
            else ++s.sent;
        }
    };
#else
    struct Session::Impl {};
#endif

    Session::Session() = default;
    Session::~Session() { close(); }

    bool Session::open(ECS::World &world, Role role, const std::string &address, int port)
    {
        if (active()) return false;
        status_ = {};
#if GENESIS_DESKTOP_UDP
        auto fail = [&](const char *why) { status_.message = why; return false; };
        const bool host = role == Role::Host;
        if ((!host && role != Role::Client) || port < (host ? 0 : 1) || port > 65535)
            return fail("Invalid role or port");
        sockaddr_in endpoint{};
        endpoint.sin_family = AF_INET;
        endpoint.sin_port = htons(uint16_t(port));
        if (inet_pton(AF_INET, address.c_str(), &endpoint.sin_addr) != 1 ||
            (!host && endpoint.sin_addr.s_addr == INADDR_ANY) || ntohl(endpoint.sin_addr.s_addr) >= 0xe0000000u)
            return fail("Enter a numeric unicast IPv4 address");
        auto impl = std::make_unique<Impl>();
        impl->revision = world.clearRevision();
        world.each<Sync>([&](ECS::Entity e, const Sync &sync) {
            if (impl->links.size() <= max_objects) impl->links.push_back({e, sync.network_id, world.entityName(e), {}});
        });
        auto &links = impl->links;
        if (links.empty() || links.size() > max_objects) return fail("Requires 1 to 32 MultiplayerSync nodes");
        std::sort(links.begin(), links.end(), [](auto &a, auto &b) { return a.id < b.id; });
        int prev = 0;
        for (const auto &link : links)
        {
            if (link.id <= prev || link.id > 65535 || !world.hasComponent<Transform>(link.entity))
                return fail("Each sync node needs a Transform and unique ID from 1 to 65535");
            const float smoothing = world.getComponent<Sync>(link.entity)->smooth_ms;
            if (!(smoothing >= 0 && smoothing <= 500)) return fail("Smoothing must be between 0 and 500 ms");
            prev = link.id;
            for (unsigned char c : std::to_string(link.id) + "/" + link.name + "\n")
                impl->layout = (impl->layout ^ c) * 16777619u;
        }
        impl->fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (impl->fd < 0 || fcntl(impl->fd, F_SETFL, O_NONBLOCK) < 0 || fcntl(impl->fd, F_SETFD, FD_CLOEXEC) < 0)
            return fail(std::strerror(errno));
        sockaddr_in local{};
        local.sin_family = AF_INET;
        if (host) local = endpoint;
        else
        {
            impl->peer = endpoint;
            if ((ntohl(endpoint.sin_addr.s_addr) >> 24) == 127)
                local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        }
        if (::bind(impl->fd, reinterpret_cast<const sockaddr *>(&local), sizeof(local)) < 0)
            return fail(std::strerror(errno));
        socklen_t n = sizeof(local);
        if (::getsockname(impl->fd, reinterpret_cast<sockaddr *>(&local), &n) < 0)
            return fail(std::strerror(errno));
        status_.local_port = ntohs(local.sin_port);
        status_.objects = unsigned(links.size());
        status_.role = role;
        impl_ = std::move(impl);
        return true;
#else
        status_.message = "UDP multiplayer requires desktop macOS or Linux";
        return false;
#endif
    }

    void Session::close()
    {
#if GENESIS_DESKTOP_UDP
        if (impl_ && impl_->peer_epoch) impl_->transmit(Leave, status_);
#endif
        impl_.reset();
        status_ = {};
    }

    void Session::setInput(Input input)
    {
#if GENESIS_DESKTOP_UDP
        if (status_.role == Role::Client)
        {
            auto axis = [](float f) { return std::isfinite(f) ? std::clamp(f, -1.f, 1.f) : 0.f; };
            impl_->input = {axis(input.x), axis(input.y), input.buttons};
        }
#endif
    }

    Input Session::remoteInput() const
    {
#if GENESIS_DESKTOP_UDP
        if (status_.role == Role::Host && status_.connected) return impl_->input;
#endif
        return {};
    }

    void Session::receive(ECS::World &world, float dt, Clock::time_point now)
    {
#if GENESIS_DESKTOP_UDP
        if (!impl_) return;
        if (world.simulationSuspended()) { close(); return; }
        if (!impl_->valid(world))
        {
            close();
            status_.message = "Sync nodes changed. Reconnect to use the new layout.";
            return;
        }
        auto &s = *impl_;
        const bool had_pose = status_.connected;
        const auto prior_epoch = s.peer_epoch;
        // A flood or a burst after a pause cannot monopolize a frame.
        for (int i = 0; i < 32; ++i)
        {
            sockaddr_in from{};
            socklen_t len = sizeof(from);
            Packet p;
            auto n = ::recvfrom(s.fd, p.words.data(), sizeof(p.words), 0, reinterpret_cast<sockaddr *>(&from), &len);
            if (n < 0) break;
            if (!s.accept(p, size_t(n), from, status_, now)) ++status_.rejected;
        }
        if (!s.peer_epoch) return;
        status_.age_ms = std::chrono::duration<double, std::milli>(now - s.last).count();
        if (now - s.last > timeout)
        {
            s.forget(status_);
            status_.message = "Peer timed out";
            return;
        }
        if (status_.role == Role::Host)
        {
            if (now - s.last > 250ms) s.input = {};
            return;
        }
        if (!status_.connected) return;
        for (const auto &l : s.links)
        {
            auto &t = *world.getComponent<Transform>(l.entity);
            auto &component = *world.getComponent<Sync>(l.entity);
            const auto &target = l.target;
            const float ms = std::clamp(component.smooth_ms, 0.f, 500.f);
            const float alpha = !had_pose || prior_epoch != s.peer_epoch || !(ms > 0.f) ? 1.f :
                1.f - std::exp(-1000.f * std::max(0.f, dt) / ms);
            component.state = target.state;
            t.setPosition(alpha == 1.f ? target.pos : t.position + (target.pos - t.position) * alpha);
            t.rotation = alpha == 1.f ? target.rot : Math::Quat::slerp(t.rotation, target.rot, alpha);
        }
#endif
    }

    void Session::send(ECS::World &world, Clock::time_point now)
    {
#if GENESIS_DESKTOP_UDP
        if (!impl_ || now < impl_->next) return;
        auto &s = *impl_;
        if (!s.valid(world))
        {
            close();
            status_.message = "Sync nodes changed. Reconnect to use the new layout.";
            return;
        }
        if (status_.role == Role::Host && !s.peer_epoch) return;
        const auto kind = status_.role == Role::Host ? (status_.connected ? Snapshot : Welcome)
                                                     : (s.peer_epoch ? Controls : Hello);
        s.transmit(kind, status_, &world);
        // Preserve cadence across small frame-time variations without bursts after a stall.
        const auto interval = (kind == Hello || kind == Welcome) ? 200ms : 33333us;
        if (s.next == Clock::time_point{} || now - s.next >= interval) s.next = now;
        s.next += interval;
#endif
    }
}
