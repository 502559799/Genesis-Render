#pragma once
#include <SDL2/SDL.h>
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Genesis::Platform
{
    struct SafeArea
    {
        float width, height; // usable extent, not the full canvas
        float left = 0, top = 0, right = 0, bottom = 0; // logical insets
        bool available = false;
    };

    // Keep the device aspect and at least the reference canvas in both axes.
    // The scene still renders to the native drawable, independently of 2D units.
    struct MobileViewport
    {
        uint32_t width, height;
        static MobileViewport fit(uint32_t w, uint32_t h)
        {
            if (!w || !h) return {960, 540};
            const double scale = std::max(960.0 / w, 540.0 / h);
            return {uint32_t(std::round(w * scale)), uint32_t(std::round(h * scale))};
        }

        SafeArea fullArea() const { return {float(width), float(height)}; }

        // Source extent and insets must share units (UIKit points or Android pixels).
        SafeArea fromInsets(double w, double h, double left, double top, double right, double bottom) const
        {
            if (!width || !height || !std::isfinite(w) || !std::isfinite(h) ||
                !(left >= 0 && right >= 0 && top >= 0 && bottom >= 0 && left + right < w && top + bottom < h))
                return fullArea();
            return {float((w - left - right) * width / w), float((h - top - bottom) * height / h),
                    float(left * width / w), float(top * height / h),
                    float(right * width / w), float(bottom * height / h), true};
        }

#if defined(GENESIS_MOBILE)
        SafeArea safeArea(SDL_Window *window) const;
#else
        SafeArea safeArea(SDL_Window *) const { return fullArea(); }
#endif

        // SDL translates the primary finger to mouse events in window points.
        SDL_Event map(SDL_Event e, uint32_t window_width, uint32_t window_height) const
        {
            if (!window_width || !window_height) return e;
            auto x = [&](int p) { return int(std::round(double(p) * width / window_width)); };
            auto y = [&](int p) { return int(std::round(double(p) * height / window_height)); };
            if (e.type == SDL_MOUSEMOTION)
            {
                e.motion.xrel = x(e.motion.x) - x(e.motion.x - e.motion.xrel);
                e.motion.yrel = y(e.motion.y) - y(e.motion.y - e.motion.yrel);
                e.motion.x = x(e.motion.x);
                e.motion.y = y(e.motion.y);
            }
            if (e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP)
            {
                e.button.x = x(e.button.x);
                e.button.y = y(e.button.y);
            }
            return e;
        }
    };
}
