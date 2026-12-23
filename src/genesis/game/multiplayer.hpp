// Two-peer, host-authoritative replication. Only the application can open a session.
#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

namespace Genesis
{
    namespace ECS
    {
        class World;
        struct MultiplayerSyncComponent
        {
            static constexpr const char *kComponentName = "MultiplayerSync";
            int network_id = 1;       // Unique in the authored scene, independent of local EntityId.
            float smooth_ms = 40.f;   // Client pose smoothing time constant; zero snaps.
            int state = 0;            // Gameplay integer, never persisted into the asset.
        };
    }

    namespace Net
    {
        enum class Role { Offline, Host, Client };
        inline const char *roleName(Role r)
        {
            return r == Role::Host ? "host" : r == Role::Client ? "client" : "offline";
        }

        struct Input
        {
            float x = 0, y = 0;
            uint16_t buttons = 0;
        };

        struct Status
        {
            Role role = Role::Offline;
            bool connected = false;
            uint16_t local_port = 0;
            unsigned objects = 0;
            uint32_t sent = 0, received = 0, rejected = 0;
            double age_ms = 0;
            std::string message;
        };

        class Session
        {
        public:
            using Clock = std::chrono::steady_clock;
            static constexpr unsigned max_objects = 32;
            Session();
            ~Session();
            Session(const Session &) = delete;
            Session &operator=(const Session &) = delete;
            // Numeric IPv4 only. For host, address is the local interface. Port 0 picks a free port.
            bool open(ECS::World &world, Role role, const std::string &address, int port);
            void close();
            const Status &status() const { return status_; }
            bool active() const { return status_.role != Role::Offline; }
            void setInput(Input input);
            Input remoteInput() const;
            void receive(ECS::World &world, float dt, Clock::time_point now = Clock::now());
            void send(ECS::World &world, Clock::time_point now = Clock::now());

        private:
            struct Impl;
            std::unique_ptr<Impl> impl_;
            Status status_;
        };
    }
}
