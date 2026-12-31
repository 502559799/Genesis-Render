#include "mobile_boot.hpp"
#include <SDL2/SDL.h>
#if defined(__ANDROID__)
#include "platform_layer/android_asset.hpp"
#include <android/asset_manager.h>
#include <android/asset_manager_jni.h>
#include <unistd.h>
#endif
#include <algorithm>
#include <filesystem>
#include <memory>

namespace Genesis::Mobile
{
    namespace
    {
#if defined(__ANDROID__)
        std::string storageRoot()
        {
            const char *dir = SDL_AndroidGetInternalStoragePath();
            if (!dir) return {};
#if defined(GENESIS_ANDROID_AAR)
            // Keep the library's font, staging area and saves out of the host's files root.
            return std::string(dir) + "/genesis-player";
#else
            return dir;
#endif
        }
#endif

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

    bool prepare(std::string &root, std::string &package)
    {
        SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "1");
        SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
        std::string base;
#if defined(__ANDROID__)
        root = storageRoot();
        if (root.empty()) return false;
        // SDL looks in filesDir *before* APK assets. A separate namespace
        // prevents a previous staged package from shadowing an app update.
        base = "genesis/";
        package = "apk://genesis/boot.gpkg";
#else
        std::unique_ptr<char, decltype(&SDL_free)> dir(SDL_GetPrefPath("Genesis", "Player"), SDL_free);
        std::unique_ptr<char, decltype(&SDL_free)> bundle(SDL_GetBasePath(), SDL_free);
        if (!dir || !bundle) return false;
        root = dir.get();
        base = bundle.get();
        package = base + "boot.gpkg";
#endif
        std::error_code ec;
        std::filesystem::create_directories(root + "/fonts", ec);
        return !ec && copyAsset(base + "DejaVuSans.ttf", root + "/fonts/DejaVuSans.ttf");
    }
}

#if defined(__ANDROID__)
namespace Genesis::Platform
{
    namespace
    {
        // Fetch the AssetManager through the public Android API. Never retain an
        // Activity across a configuration change or assume SDL_RWops internals.
        AAsset *openAsset(const char *name)
        {
            auto *env = static_cast<JNIEnv *>(SDL_AndroidGetJNIEnv());
            if (!env || env->ExceptionCheck()) return nullptr;
            if (env->PushLocalFrame(8) < 0)
            {
                env->ExceptionClear();
                return nullptr;
            }
            auto open = [&]() -> AAsset * {
                auto activity = static_cast<jobject>(SDL_AndroidGetActivity());
                if (!activity || env->ExceptionCheck()) return nullptr;
                auto type = env->GetObjectClass(activity);
                if (!type) return nullptr;
                auto method = env->GetMethodID(type, "getAssets", "()Landroid/content/res/AssetManager;");
                if (!method) return nullptr;
                auto assets = env->CallObjectMethod(activity, method);
                if (env->ExceptionCheck() || !assets) return nullptr;
                auto *manager = AAssetManager_fromJava(env, assets);
                return manager ? AAssetManager_open(manager, name, AASSET_MODE_BUFFER) : nullptr;
            };
            AAsset *asset = open();
            if (env->ExceptionCheck()) env->ExceptionClear();
            env->PopLocalFrame(nullptr);
            return asset;
        }
    }

    std::shared_ptr<const uint8_t> openAndroidBootAsset(size_t &size, std::string &staged)
    {
        const char *name = "genesis/boot.gpkg";
        std::unique_ptr<AAsset, decltype(&AAsset_close)> asset(openAsset(name), AAsset_close);
        off64_t offset = 0, length = 0;
        // Confirm the APK entry is stored before requesting a direct view.
        // AAsset_getBuffer on a deflated entry would inflate it all at once.
        const int fd = asset ? AAsset_openFileDescriptor64(asset.get(), &offset, &length) : -1;
        if (fd >= 0)
        {
            ::close(fd);
            if (length > 0 && length <= (2LL << 30))
            {
                if (const auto *data = static_cast<const uint8_t *>(AAsset_getBuffer(asset.get())))
                {
                    size = static_cast<size_t>(length);
                    return {std::shared_ptr<AAsset>(std::move(asset)), data};
                }
            }
        }
        asset.reset();
        const auto root = Mobile::storageRoot();
        if (root.empty()) return {};
        const auto path = root + "/boot.gpkg";
        if (Mobile::copyAsset(name, path)) staged = path;
        return {};
    }
}
#endif
