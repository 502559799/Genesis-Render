#pragma once

#include "ecs/ecs.hpp"
#include "vision/camera_capture.hpp"
#include "vision/vision_components.hpp"

namespace Genesis::Render { class RenderSystem; }

namespace Genesis::Vision
{
    // One device per world. Only an interactive host can grant access;
    // neither serialized components nor script bindings can grant it.
    class VisionSystem final : public ECS::System
    {
    public:
        explicit VisionSystem(Render::RenderSystem *renderer, bool interactive);
        ~VisionSystem() override;
        const char *name() const override { return "VisionSystem"; }
        int32_t order() const override { return 40; } // Publish before ScriptSystem.
        void update(ECS::World &world, float dt) override;
        static ECS::CameraCaptureComponent *requested(ECS::World &world);
        bool allowCamera(ECS::World &world, const std::string &model_dir);
        bool cameraAllowed() const;
        void stop(ECS::World &world);

        // Native test hosts only. A replay never reports a live device.
        bool submitReplay(CameraFrame frame, VisionResult result);

    private:
        struct State;
        std::unique_ptr<State> state_;
    };
}
