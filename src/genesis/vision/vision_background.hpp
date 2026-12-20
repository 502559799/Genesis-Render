#pragma once

namespace Genesis::Render { class RenderSystem; }

namespace Genesis::Vision
{
    struct CameraFrame;

    // Main thread, one producer per renderer. Stop before destroying the renderer.
    class VisionBackground
    {
    public:
        explicit VisionBackground(Render::RenderSystem &render);
        ~VisionBackground();
        VisionBackground(const VisionBackground &) = delete;
        VisionBackground &operator=(const VisionBackground &) = delete;

        void present(const CameraFrame &frame, bool mirror);
        void clear();

    private:
        Render::RenderSystem &render_;
        bool active_ = false;
    };
}
