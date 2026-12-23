#include "editor/ui/preview_texture.hpp"
#include "engine/engine.hpp"
#include "resource/resource_types.hpp"

#include <algorithm>
#include <cstring>

namespace Genesis::Editor
{
    // Bound both compressed input and decoded size before passing the PNG to
    // the engine. These are UI images, not imports into the active project.
    RHI::RHITexture *uploadPreview(Engine &engine, const GameLibrary::Cover &cover, unsigned max_side)
    {
        const auto bytes = GameLibrary::readCover(cover);
        if (bytes.size() < 24 || std::memcmp(bytes.data(), "\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16)) return nullptr;
        auto dimension = [&](size_t i) {
            return uint32_t(bytes[i]) << 24 | uint32_t(bytes[i + 1]) << 16 |
                   uint32_t(bytes[i + 2]) << 8 | uint32_t(bytes[i + 3]);
        };
        const auto w = dimension(16), h = dimension(20);
        if (!w || !h || w > 4096 || h > 4096 || w * h > 9 * 1024 * 1024) return nullptr;
        auto image = ResourceIO::loadImageFromMemory(bytes.data(), bytes.size(), "editor.preview");
        if (!image || image->width != w || image->height != h || image->pixels.size() != w * h * 4) return nullptr;

        RHI::TextureDesc desc;
        desc.name = "editor.preview";
        desc.usage |= uint32_t(RHI::TextureUsageFlagBits::TransferDst);
        const float scale = std::min(1.f, float(max_side) / std::max(w, h));
        desc.width = std::max(1u, uint32_t(w * scale));
        desc.height = std::max(1u, uint32_t(h * scale));
        auto *pixels = image->pixels.data();
        if (scale < 1.f)
            for (uint32_t y = 0; y < desc.height; ++y)
                for (uint32_t x = 0; x < desc.width; ++x)
                {
                    const auto src = (y * h / desc.height) * w + x * w / desc.width;
                    const auto dst = y * desc.width + x;
                    if (src != dst) std::memcpy(pixels + dst * 4, pixels + src * 4, 4);
                }
        auto *texture = engine.device()->createTexture(desc);
        if (texture) engine.device()->writeTexture(texture, pixels, desc.width * desc.height * 4, desc.width, desc.height);
        return texture;
    }

    void releasePreview(Engine &engine, RHI::RHITexture *texture)
    {
        if (!texture) return;
        engine.render().forgetTexture(texture);
        engine.render().frames().release(texture);
    }
}
