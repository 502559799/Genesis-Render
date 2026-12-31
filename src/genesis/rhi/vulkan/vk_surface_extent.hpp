#pragma once

#include <cstdint>

namespace Genesis::RHI
{
    // A resumed Android SurfaceView can first report the inset window and
    // settle to fullscreen without another resize event or OUT_OF_DATE.
    // Sample after successful presents, not on every SUBOPTIMAL rotation.
    inline bool checkAndroidSurfaceExtent(uint64_t frames_since_attach)
    {
        return frames_since_attach == 1 || frames_since_attach == 4 ||
               frames_since_attach == 16 || frames_since_attach == 64;
    }

    inline bool surfaceExtentChanged(uint32_t width, uint32_t height, uint32_t current_width, uint32_t current_height)
    {
        // Minimized and application-selected extents do not specify a new size.
        return width && height && width != UINT32_MAX && height != UINT32_MAX &&
               (width != current_width || height != current_height);
    }
}
