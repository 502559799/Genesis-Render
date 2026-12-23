#pragma once

#include <memory>
#include <string>

namespace Genesis
{
    class Engine;

    namespace Editor
    {
        class RegressionPanel
        {
        public:
            RegressionPanel();
            ~RegressionPanel();
            void setReportFolder(const std::string &dir);
            void draw(Engine &engine, const std::string &scene, const std::string &assets, bool dirty);
            void releaseImages(Engine &engine);
            void shutdown(Engine &engine);

        private:
            struct State;
            std::unique_ptr<State> state_;
        };
    }
}
