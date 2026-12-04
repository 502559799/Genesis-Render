#pragma once

#include "renderer/command_buffer.hpp"

#include <algorithm>
#include <cmath>

namespace Demo
{
    // The game artwork and pointer hit areas share one 1280 x 720 design space.
    struct GameViewport
    {
        GameViewport(float width, float height)
            : scale(std::min(width / 1280.0f, height / 720.0f)),
              left((width - 1280.0f * scale) * 0.5f),
              top((height - 720.0f * scale) * 0.5f) {}

        float scale, left, top;
    };

    struct GameCanvas : GameViewport
    {
        GameCanvas(Genesis::Render::CommandBuffer &commands, float width, float height)
            : GameViewport(width, height), cb(commands) {}

        void rect(float x, float y, float w, float h, const Genesis::Math::Color &color) const
        {
            // Clip moving pipes and clouds at the edge of the letterbox.
            const float x0 = std::max(x, 0.f), y0 = std::max(y, 0.f);
            const float x1 = std::min(x + w, 1280.f), y1 = std::min(y + h, 720.f);
            if (x1 > x0 && y1 > y0)
                cb.drawRect(left + x0 * scale, top + y0 * scale, (x1 - x0) * scale, (y1 - y0) * scale, color);
        }

        void circle(float x, float y, float radius, const Genesis::Math::Color &color, float step) const
        {
            for (float dy = -radius; dy <= radius; dy += step)
            {
                const float half = std::sqrt(std::max(0.f, radius * radius - dy * dy));
                rect(x - half, y + dy, half * 2, step + 0.5f, color);
            }
        }

        void text(const std::string &value, float x, float y, float size, const Genesis::Math::Color &color,
                  Genesis::Text::TextAlign align = Genesis::Text::TextAlign::Left, float outline = 0.f) const
        {
            cb.drawText(value, left + x * scale, top + y * scale, size * scale, color, align, outline * scale);
        }

        Genesis::Render::CommandBuffer &cb;
    };

    inline Genesis::Math::Color lerpColor(const Genesis::Math::Color &a, const Genesis::Math::Color &b, float t)
    {
        return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t,
                a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
    }
}
