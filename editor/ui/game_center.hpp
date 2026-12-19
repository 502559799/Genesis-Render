#pragma once

#include <memory>
#include <string>

namespace Genesis
{
    class Engine;

    namespace Editor
    {
        class GameCenter
        {
        public:
            struct Action
            {
                enum Kind { None, Play, Edit, NewGame };
                Kind kind = None;
                std::string path;
            };

            GameCenter();
            ~GameCenter();
            Action draw(Engine &engine, const std::string &current_scene, bool can_switch);
            void drawDraftPreview(Engine &engine, const std::string &png);
            void remember(const std::string &scene_or_package);
            bool exportingMobile();
            void cancelMobileExport();
            // Call before Engine::shutdown, even when the library was never shown.
            void shutdown(Engine &engine);

        private:
            struct State;
            std::unique_ptr<State> state_;
        };
    }
}
