#include "vision/vision_background.hpp"
#include "vision/camera_capture.hpp"
#include "renderer/render_system.hpp"

namespace Genesis::Vision
{
    VisionBackground::VisionBackground(Render::RenderSystem &render) : render_(render) {}

    VisionBackground::~VisionBackground()
    {
        clear();
    }

    void VisionBackground::present(const CameraFrame &frame, bool mirror)
    {
        if (render_.updateSceneBackground(frame.rgba, frame.width, frame.height, mirror))
            active_ = true;
    }

    void VisionBackground::clear()
    {
        if (!active_) return;
        render_.clearSceneBackground();
        active_ = false;
    }
}
