#pragma once

#include "editor/core/game_library.hpp"

namespace Genesis
{
    class Engine;
    namespace RHI { class RHITexture; }

    namespace Editor
    {
        RHI::RHITexture *uploadPreview(Engine &engine, const GameLibrary::Cover &cover, unsigned max_side = 512);
        void releasePreview(Engine &engine, RHI::RHITexture *texture);
    }
}
