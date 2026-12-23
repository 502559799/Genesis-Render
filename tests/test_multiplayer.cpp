#include "test_framework.hpp"
#include "ecs/components.hpp"
#include "game/multiplayer.hpp"

#include <cmath>
#include <limits>
#include <thread>

#if !defined(__EMSCRIPTEN__) && !defined(GENESIS_MOBILE) && (defined(__APPLE__) || defined(__linux__))
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

namespace
{
    using namespace Genesis;
    using namespace std::chrono_literals;
    using Sync = ECS::MultiplayerSyncComponent;
    using Transform = ECS::TransformComponent;
    using Net::Role;
    using Net::Session;
    constexpr auto loopback = "127.0.0.1";

    ECS::Entity node(ECS::World &w, const char *name, int id, float smooth_ms = 0)
    {
        const auto e = w.createEntity(name);
        w.addComponent<Transform>(e);
        w.addComponent<Sync>(e, {id, smooth_ms, 0});
        return e;
    }

    struct Pair
    {
        ECS::World a, b;
        Session host, guest;
        Session::Clock::time_point now = Session::Clock::now();

        bool open()
        {
            return host.open(a, Role::Host, loopback, 0) &&
                   guest.open(b, Role::Client, loopback, host.status().local_port);
        }
        // The loopback queue is asynchronous on macOS. Pump without advancing
        // simulated time until the datagram arrives, then advance smoothing once.
        void pump(Session &receiver, ECS::World &world, unsigned expected)
        {
            const auto &s = receiver.status();
            const auto target = s.received + s.rejected + expected;
            const auto deadline = Session::Clock::now() + 200ms;
            while (s.received + s.rejected < target && Session::Clock::now() < deadline)
            {
                receiver.receive(world, 0, now);
                if (s.received + s.rejected < target) std::this_thread::sleep_for(100us);
            }
            receiver.receive(world, .04f, now);
        }
        void step()
        {
            now += 40ms;
            auto sent = guest.status().sent;
            guest.send(b, now);
            pump(host, a, guest.status().sent > sent ? 1 : 0);
            sent = host.status().sent;
            host.send(a, now);
            pump(guest, b, host.status().sent > sent ? 1 : 0);
        }
    };

    TEST(Multiplayer, ReplicationAndAuthority)
    {
        Pair p;
        auto e = node(p.a, "Block", 65535);
        auto f = node(p.a, "Ball", 2);
        p.b.createEntity("Local HUD");
        auto g = node(p.b, "Ball", 2);
        auto h = node(p.b, "Block", 65535, 40);
        auto &tr = *p.a.getComponent<Transform>(e);
        tr.setPosition({2, 3, 5});
        tr.setEulerDegrees(20, 75, -36);
        p.a.getComponent<Sync>(f)->state = -75;
        CHECK(!p.host.active());
        CHECK(p.open());
        CHECK(p.host.status().local_port != 0);
        CHECK(!p.host.status().connected);
        p.step();
        CHECK(!p.guest.status().connected);
        p.guest.setInput({-2, .5f, 65535});
        p.step();
        CHECK(p.host.status().connected && p.guest.status().connected);
        CHECK(p.host.status().objects == 2);
        CHECK(p.b.getComponent<Sync>(g)->state == -75);
        auto &other = *p.b.getComponent<Transform>(h);
        CHECK_NEAR(other.position.x, 2.f, .0001f);
        CHECK_NEAR(other.position.z, 5.f, .0001f);
        CHECK_NEAR(other.rotation.y, tr.rotation.y, .0001f);
        CHECK_NEAR(other.rotation.w, tr.rotation.w, .0001f);
        CHECK_NEAR(p.host.remoteInput().x, -1, .0001f);
        CHECK_NEAR(p.host.remoteInput().y, .5, .0001f);
        CHECK(p.host.remoteInput().buttons == 65535);
        CHECK(p.guest.remoteInput().buttons == 0);
        p.host.send(p.a, p.now + 10ms);
        CHECK(p.host.status().sent == 2);

        tr.setPosition({12, 3, 5});
        p.b.getComponent<Sync>(g)->state = 999;
        p.b.getComponent<Transform>(g)->setPosition({3, 2, 1});
        p.guest.setInput({std::numeric_limits<float>::quiet_NaN(), 0, 0});
        p.step();
        CHECK_NEAR(other.position.x, 12.f - 10.f * std::exp(-1.f), .0001f);
        CHECK(p.host.remoteInput().x == 0);
        CHECK(p.a.getComponent<Sync>(f)->state == -75);
        CHECK(p.b.getComponent<Sync>(g)->state == -75);
        CHECK(p.a.getComponent<Transform>(f)->position.x == 0);
        CHECK(p.b.getComponent<Transform>(g)->position.x == 0);
        CHECK(!p.host.status().rejected && !p.guest.status().rejected);
    }

    TEST(Multiplayer, TimeoutLeaveRejoinAndWorldChanges)
    {
        Pair p;
        auto e = node(p.a, "Ball", 1);
        auto g = node(p.b, "Ball", 1, 500);
        CHECK(p.open());
        p.guest.setInput({0, .7f, 1});
        p.step();
        p.step();
        CHECK(p.host.remoteInput().buttons == 1);
        p.host.receive(p.a, .04f, p.now + 260ms);
        CHECK(p.host.remoteInput().buttons == 0 && p.host.status().connected);
        p.now += 4s;
        p.host.receive(p.a, .04f, p.now);
        p.guest.receive(p.b, .04f, p.now);
        CHECK(!p.host.status().connected && !p.guest.status().connected);
        CHECK(p.host.active() && p.guest.active());
        p.a.getComponent<Transform>(e)->setPosition({19, 0, 0});
        p.step();
        p.step();
        CHECK(p.host.status().connected && p.guest.status().connected);
        CHECK(p.b.getComponent<Transform>(g)->position.x == 19);
        p.guest.close();
        p.pump(p.host, p.a, 1);
        CHECK(!p.host.status().connected);
        CHECK(p.guest.open(p.b, Role::Client, loopback, p.host.status().local_port));
        p.step();
        p.step();
        CHECK(p.host.status().connected && p.guest.status().connected);
        node(p.a, "New", 2);
        p.host.send(p.a, p.now + 50ms);
        CHECK(!p.host.active());
        p.b.clear();
        p.guest.receive(p.b, .04f, p.now);
        CHECK(!p.guest.active());
    }

    TEST(Multiplayer, InvalidConfigurationAndMismatchedScenes)
    {
        Pair p;
        CHECK(!p.host.open(p.a, Role::Host, loopback, 0));
        node(p.a, "Ball", 1);
        auto extra = node(p.a, "Extra", 1);
        CHECK(!p.host.open(p.a, Role::Host, loopback, 0));
        p.a.removeComponent<Sync>(extra);
        CHECK(!p.host.open(p.a, Role::Host, "not-an-address", 3000));
        CHECK(!p.host.open(p.a, Role::Host, loopback, 65536));
        CHECK(!p.host.open(p.a, Role::Client, loopback, 0));
        CHECK(!p.host.open(p.a, Role::Client, "0.0.0.0", 3000));
        CHECK(!p.host.open(p.a, Role::Client, "224.1.2.3", 3000));
        auto other = node(p.b, "Different", 1);
        CHECK(p.open());
        Session occupied;
        CHECK(!occupied.open(p.a, Role::Host, loopback, p.host.status().local_port));
        p.step();
        CHECK(!p.host.status().connected && p.host.status().rejected == 1);
        CHECK(p.host.status().message.find("mismatch") != std::string::npos);
        p.b.setEntityName(other, "Ball");
        p.step();
        CHECK(!p.guest.active());
        for (int i = 2; i <= 33; ++i) node(p.b, "TooMany", i);
        CHECK(!p.guest.open(p.b, Role::Client, loopback, p.host.status().local_port));
    }

    TEST(Multiplayer, BadPacketsAndInvalidHostPose)
    {
        Pair p;
        const auto a = node(p.a, "Ball", 1);
        const auto b = node(p.b, "Ball", 1);
        CHECK(p.open());
        const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        CHECK(fd >= 0);
        if (fd < 0) return;
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(p.host.status().local_port);
        char data[1400]{};
        for (size_t n : {3, 24, 1400})
            CHECK(::sendto(fd, data, n, 0, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == ssize_t(n));
        ::close(fd);
        p.pump(p.host, p.a, 3);
        CHECK(p.host.status().rejected == 3);
        CHECK(!p.host.status().connected);
        p.step();
        p.step();
        CHECK(p.guest.status().connected);
        p.a.getComponent<Transform>(a)->setPosition({INFINITY, 0, 0});
        p.a.getComponent<Sync>(a)->state = 7;
        p.step();
        CHECK(!p.host.status().message.empty());
        CHECK(p.b.getComponent<Sync>(b)->state == 0);
        p.a.getComponent<Transform>(a)->setPosition({1, 2, 3});
        p.step();
        CHECK(p.b.getComponent<Sync>(b)->state == 7);
    }
}
#endif
