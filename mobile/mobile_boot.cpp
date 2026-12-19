#include "mobile_boot.hpp"
#include <SDL2/SDL.h>
#include <algorithm>
#include <filesystem>
#include <memory>

namespace Genesis::Mobile
{
    namespace
    {
        // SDL_RWFromFile reads both Android AssetManager entries and normal iOS bundle files.
        bool copyAsset(const std::string &source, const std::string &destination)
        {
            using File = std::unique_ptr<SDL_RWops, decltype(&SDL_RWclose)>;
            File in(SDL_RWFromFile(source.c_str(), "rb"), SDL_RWclose);
            if (!in) return false;
            auto remaining = SDL_RWsize(in.get());
            if (remaining <= 0)
            {
                SDL_SetError("Empty or unreadable asset: %s", source.c_str());
                return false;
            }
            File out(SDL_RWFromFile(destination.c_str(), "wb"), SDL_RWclose);
            if (!out) return false;
            char buffer[32768];
            while (remaining > 0)
            {
                size_t n = SDL_RWread(in.get(), buffer, 1, std::min<Sint64>(sizeof(buffer), remaining));
                if (!n || SDL_RWwrite(out.get(), buffer, 1, n) != n) return false;
                remaining -= n;
            }
            return SDL_RWclose(out.release()) == 0;
        }
    }

    bool prepare(std::string &root)
    {
        SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "1");
        SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
        std::string base;
#if defined(__ANDROID__)
        const char *dir = SDL_AndroidGetInternalStoragePath();
        if (!dir) return false;
        // SDL looks in filesDir *before* APK assets. A separate namespace
        // prevents a previous staged package from shadowing an app update.
        base = "genesis/";
        root = dir;
#else
        std::unique_ptr<char, decltype(&SDL_free)> dir(SDL_GetPrefPath("Genesis", "Player"), SDL_free);
        std::unique_ptr<char, decltype(&SDL_free)> bundle(SDL_GetBasePath(), SDL_free);
        if (!dir || !bundle) return false;
        root = dir.get();
        base = bundle.get();
#endif
        std::error_code ec;
        std::filesystem::create_directories(root + "/fonts", ec);
        return !ec && copyAsset(base + "boot.gpkg", root + "/boot.gpkg") &&
               copyAsset(base + "DejaVuSans.ttf", root + "/fonts/DejaVuSans.ttf");
    }
}
